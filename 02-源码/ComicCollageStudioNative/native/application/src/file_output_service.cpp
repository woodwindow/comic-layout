#include "ccs/app/file_output_service.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "nlohmann/json.hpp"

namespace ccs::app {
namespace {

using Json = nlohmann::json;

constexpr const char* kManifestName = ".ccs_output_manifest.json";

std::string manifest_stage_name(ports::ManifestStage stage) {
  switch (stage) {
    case ports::ManifestStage::kPlanned:
      return "planned";
    case ports::ManifestStage::kWrittenToStaging:
      return "written_to_staging";
    case ports::ManifestStage::kVerified:
      return "verified";
    case ports::ManifestStage::kCommitted:
      return "committed";
    case ports::ManifestStage::kBackedUp:
      return "backed_up";
    case ports::ManifestStage::kFailed:
      return "failed";
  }
  return "unknown";
}

ports::ManifestStage parse_stage(const std::string& text) {
  if (text == "written_to_staging") return ports::ManifestStage::kWrittenToStaging;
  if (text == "verified") return ports::ManifestStage::kVerified;
  if (text == "committed") return ports::ManifestStage::kCommitted;
  if (text == "backed_up") return ports::ManifestStage::kBackedUp;
  if (text == "failed") return ports::ManifestStage::kFailed;
  return ports::ManifestStage::kPlanned;
}

}  // namespace

std::string manifest_to_json(const ports::OutputManifest& manifest) {
  Json document;
  document["schemaVersion"] = manifest.schema_version;
  document["jobId"] = manifest.job_id;
  document["controlledRoot"] = manifest.controlled_root;
  document["targetPath"] = manifest.target_path;
  document["stagingPath"] = manifest.staging_path;
  document["backupPath"] = manifest.backup_path;
  document["committed"] = manifest.committed;
  if (!manifest.recovery_note.empty()) {
    document["recoveryNote"] = manifest.recovery_note;
  }
  Json entries = Json::array();
  for (const ports::ManifestEntry& entry : manifest.entries) {
    Json item;
    item["relativeName"] = entry.relative_name;
    item["stage"] = manifest_stage_name(entry.stage);
    item["bytes"] = entry.bytes_written;
    if (!entry.error.empty()) {
      item["error"] = entry.error;
    }
    entries.push_back(std::move(item));
  }
  document["entries"] = std::move(entries);
  return document.dump(1, ' ', false, Json::error_handler_t::replace);
}

core::Result<ports::OutputManifest> manifest_from_json(const std::string& json) {
  const Json document = Json::parse(json, nullptr, false);
  if (document.is_discarded() || !document.is_object()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument,
                             "输出清单不是合法的 JSON 对象。");
  }
  ports::OutputManifest manifest;
  if (document.contains("schemaVersion") && document["schemaVersion"].is_number_integer()) {
    manifest.schema_version = document["schemaVersion"].get<int>();
  }
  auto read_string = [&](const char* key) -> std::string {
    if (document.contains(key) && document[key].is_string()) {
      return document[key].get<std::string>();
    }
    return {};
  };
  manifest.job_id = read_string("jobId");
  manifest.controlled_root = read_string("controlledRoot");
  manifest.target_path = read_string("targetPath");
  manifest.staging_path = read_string("stagingPath");
  manifest.backup_path = read_string("backupPath");
  manifest.recovery_note = read_string("recoveryNote");
  manifest.committed = document.contains("committed") && document["committed"].is_boolean() &&
                       document["committed"].get<bool>();

  if (document.contains("entries") && document["entries"].is_array()) {
    for (const Json& item : document["entries"]) {
      if (!item.is_object()) continue;
      ports::ManifestEntry entry;
      if (item.contains("relativeName") && item["relativeName"].is_string()) {
        entry.relative_name = item["relativeName"].get<std::string>();
      }
      if (item.contains("stage") && item["stage"].is_string()) {
        entry.stage = parse_stage(item["stage"].get<std::string>());
      }
      if (item.contains("bytes") && item["bytes"].is_number_unsigned()) {
        entry.bytes_written = item["bytes"].get<std::uint64_t>();
      }
      if (item.contains("error") && item["error"].is_string()) {
        entry.error = item["error"].get<std::string>();
      }
      manifest.entries.push_back(std::move(entry));
    }
  }
  return manifest;
}

struct FileOutputService::Impl {
  std::string target_path;
  std::string staging_path;
  std::string backup_path;
  std::string manifest_path;
  ports::OutputManifest manifest;
  bool begun = false;
  bool finished = false;
  ports::ExistingTargetPolicy policy = ports::ExistingTargetPolicy::kBackupWholeTarget;

  [[nodiscard]] ports::ManifestEntry* find_entry(const std::string& relative_name) {
    for (ports::ManifestEntry& entry : manifest.entries) {
      if (entry.relative_name == relative_name) {
        return &entry;
      }
    }
    return nullptr;
  }

  [[nodiscard]] core::Result<void> write_manifest() {
    // The manifest lives in the STAGING directory until commit, then beside the output.
    // Writing it to staging first means an interrupted run leaves the manifest with the
    // partial data.
    const std::string path = adapters::win32::join_path(staging_path, kManifestName);
    const std::string json = manifest_to_json(manifest);
    const std::vector<std::uint8_t> bytes(json.begin(), json.end());
    return adapters::win32::write_file_atomic(path, bytes);
  }
};

FileOutputService::FileOutputService() : impl_(std::make_unique<Impl>()) {}

FileOutputService::~FileOutputService() {
  // Never leave a staging directory behind on an abnormal exit path.
  if (impl_->begun && !impl_->finished) {
    rollback();
  }
}

core::Result<PreflightReport> FileOutputService::preflight(const std::string& utf8_source,
                                                          const std::string& utf8_target,
                                                          std::uint64_t estimated_bytes) {
  PreflightReport report;

  if (utf8_target.empty()) {
    report.problems.push_back("未指定输出目录。");
    return report;
  }

  const auto target_absolute = adapters::win32::absolute_path(utf8_target, true);
  if (!target_absolute.ok()) {
    report.problems.push_back("输出目录路径无效。");
    return report;
  }

  // Same directory: writing output over the inputs would destroy the source.
  if (!utf8_source.empty()) {
    const auto same = adapters::win32::is_same_or_under(*target_absolute, utf8_source);
    if (same.ok() && *same) {
      report.raw.source_equals_target = true;
      report.problems.push_back("输出目录与输入目录相同；正式导出不会覆盖源目录。");
    }
    // Target inside source: an output nested in the input would be re-scanned next run.
    const auto nested_in_source = adapters::win32::is_same_or_under(*target_absolute, utf8_source);
    if (nested_in_source.ok() && *nested_in_source &&
        *target_absolute != utf8_source) {
      report.raw.target_nested_in_source = true;
      report.problems.push_back("输出目录位于输入目录内部；请选择输入目录之外的位置。");
    }
    // Source inside target: cleaning the target would delete the inputs.
    const auto source_in_target = adapters::win32::is_same_or_under(utf8_source, *target_absolute);
    if (source_in_target.ok() && *source_in_target &&
        *target_absolute != utf8_source) {
      report.raw.source_nested_in_target = true;
      report.problems.push_back("输入目录位于输出目录内部；输出时可能覆盖源文件。");
    }
  }

  if (!adapters::win32::is_directory(*target_absolute)) {
    // A missing target is normal: it is created on demand.  What matters is that its
    // PARENT is writable.
    const std::string parent = adapters::win32::parent_path(*target_absolute);
    report.raw.target_missing = true;
    if (!parent.empty() && !adapters::win32::is_writable(parent)) {
      report.problems.push_back("输出目录不可写：" + *target_absolute);
    } else {
      report.warnings.push_back("输出目录不存在，将在导出时创建。");
    }
  } else if (!adapters::win32::is_writable(*target_absolute)) {
    report.problems.push_back("输出目录不可写：" + *target_absolute);
  } else {
    report.raw.target_writable = true;
  }

  // Available space is checked against the volume that will receive the output.  A target
  // that does not exist yet still has a volume, so walk up to an existing ancestor rather
  // than reporting "unknown" and skipping the check.
  std::string space_probe = *target_absolute;
  if (!adapters::win32::is_directory(space_probe)) {
    for (int guard = 0; guard < 64; ++guard) {
      const std::string parent = adapters::win32::parent_path(space_probe);
      if (parent.empty() || parent == space_probe) {
        break;
      }
      space_probe = parent;
      if (adapters::win32::is_directory(space_probe)) {
        break;
      }
    }
  }
  if (const auto available = adapters::win32::available_bytes(space_probe); available.ok()) {
    report.raw.available_bytes = *available;
  }

  report.raw.required_bytes_estimate = estimated_bytes;
  if (report.raw.available_bytes > 0 && estimated_bytes > 0 &&
      estimated_bytes > report.raw.available_bytes) {
    report.problems.push_back("磁盘剩余空间不足：需要约 " +
                              std::to_string(estimated_bytes / (1024 * 1024)) + " MiB，可用约 " +
                              std::to_string(report.raw.available_bytes / (1024 * 1024)) + " MiB。");
  }

  report.ok = report.problems.empty() && !report.raw.source_equals_target;
  if (report.ok && report.raw.source_equals_target) {
    report.ok = false;
  }
  return report;
}

core::Result<void> FileOutputService::begin(const std::string& utf8_target,
                                            const std::string& job_id,
                                            ports::ExistingTargetPolicy policy) {
  if (impl_->begun) {
    return core::Error::make(core::ErrorCode::kInternalError, "输出会话已开始。");
  }
  const auto absolute = adapters::win32::absolute_path(utf8_target, true);
  if (!absolute.ok()) {
    return absolute.error();
  }
  impl_->target_path = *absolute;

  // Staging lives on the SAME volume as the target, so commit is a rename where possible
  // (and a copy+verify where it is not).  It is a sibling directory, not a subdirectory of
  // the target, so a partial commit never appears as a complete target.
  const std::string parent = adapters::win32::parent_path(*absolute);
  const std::string leaf = adapters::win32::file_name(*absolute);
  impl_->staging_path =
      adapters::win32::join_path(parent, "." + leaf + ".staging-" + job_id);
  impl_->backup_path = adapters::win32::join_path(parent, "." + leaf + ".backup-" + job_id);
  // A previous run may have left a backup with this job id (a re-run of the same logical
  // job).  Remove only that stale directory before reusing the name: it lies in the
  // controlled "." prefix namespace this service owns, never in user-visible output.
  (void)adapters::win32::remove_directory_tree(impl_->backup_path);
  (void)adapters::win32::remove_directory_tree(impl_->staging_path);

  const auto created = adapters::win32::create_directories(impl_->staging_path);
  if (!created.ok()) {
    return created.error();
  }

  impl_->manifest = ports::OutputManifest{};
  impl_->manifest.schema_version = 1;
  impl_->manifest.job_id = job_id;
  impl_->manifest.controlled_root = impl_->staging_path;
  impl_->manifest.target_path = impl_->target_path;
  impl_->manifest.staging_path = impl_->staging_path;
  impl_->manifest.backup_path = impl_->backup_path;
  impl_->manifest.committed = false;
  impl_->begun = true;
  impl_->finished = false;
  impl_->policy = policy;
  return core::make_ok();
}

const std::string& FileOutputService::staging_path() const { return impl_->staging_path; }

core::Result<void> FileOutputService::note_written(const std::string& relative_name) {
  if (!impl_->begun) {
    return core::Error::make(core::ErrorCode::kInternalError, "输出会话尚未开始。");
  }
  const std::string path = adapters::win32::join_path(impl_->staging_path, relative_name);
  const auto stat = adapters::win32::stat_path(path);
  if (!stat.ok()) {
    return stat.error();
  }
  ports::ManifestEntry* entry = impl_->find_entry(relative_name);
  if (entry == nullptr) {
    ports::ManifestEntry created;
    created.relative_name = relative_name;
    impl_->manifest.entries.push_back(created);
    entry = &impl_->manifest.entries.back();
  }
  entry->stage = ports::ManifestStage::kWrittenToStaging;
  entry->bytes_written = stat->size_bytes;
  entry->error.clear();
  return impl_->write_manifest();
}

core::Result<void> FileOutputService::note_copied(const std::string& relative_name,
                                                  const std::string& source_path) {
  if (!impl_->begun) {
    return core::Error::make(core::ErrorCode::kInternalError, "输出会话尚未开始。");
  }
  const std::string staged = adapters::win32::join_path(impl_->staging_path, relative_name);
  const auto copied = adapters::win32::copy_file_verified(source_path, staged);
  if (!copied.ok()) {
    return copied.error();
  }
  return note_written(relative_name);
}

core::Result<void> FileOutputService::verify() {
  if (!impl_->begun) {
    return core::Error::make(core::ErrorCode::kInternalError, "输出会话尚未开始。");
  }
  if (impl_->manifest.entries.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument,
                             "没有任何输出文件；空结果不会被当作成功。");
  }
  for (ports::ManifestEntry& entry : impl_->manifest.entries) {
    const std::string path = adapters::win32::join_path(impl_->staging_path, entry.relative_name);
    const auto stat = adapters::win32::stat_path(path);
    if (!stat.ok()) {
      entry.stage = ports::ManifestStage::kFailed;
      entry.error = "暂存文件缺失。";
      impl_->write_manifest();
      return core::Error::make(core::ErrorCode::kInternalError,
                               "暂存文件缺失，导出不会提交。",
                               "file=" + entry.relative_name);
    }
    if (stat->size_bytes != entry.bytes_written) {
      entry.stage = ports::ManifestStage::kFailed;
      entry.error = "文件大小与记录不一致。";
      impl_->write_manifest();
      return core::Error::make(core::ErrorCode::kInternalError,
                               "暂存文件大小与记录不一致，导出不会提交。",
                               "file=" + entry.relative_name);
    }
    entry.stage = ports::ManifestStage::kVerified;
  }
  return impl_->write_manifest();
}

core::Result<void> FileOutputService::commit() {
  if (!impl_->begun) {
    return core::Error::make(core::ErrorCode::kInternalError, "输出会话尚未开始。");
  }

  // Refuse to commit anything that is not verified: a partial directory that looks
  // complete is worse than a clear failure.
  for (const ports::ManifestEntry& entry : impl_->manifest.entries) {
    if (entry.stage != ports::ManifestStage::kVerified) {
      return core::Error::make(core::ErrorCode::kInternalError,
                               "存在未通过校验的输出文件，拒绝提交。",
                               "file=" + entry.relative_name);
    }
  }

  // Back up any pre-existing content instead of deleting it -- unless this run's artefacts
  // are meant to coexist with what is already there (cover canvas + unfold + size report
  // in one folder). In merge mode an existing name is a conflict, reported below, never a
  // silent replacement and never a reason to move the whole previous result away.
  if (impl_->policy == ports::ExistingTargetPolicy::kBackupWholeTarget &&
      adapters::win32::is_directory(impl_->target_path)) {
    const auto existing = adapters::win32::list_directory_entries(impl_->target_path);
    if (existing.ok() && !existing->empty()) {
      const auto backup_created = adapters::win32::create_directories(impl_->backup_path);
      if (!backup_created.ok()) {
        return backup_created.error();
      }
      for (const std::string& name : *existing) {
        const std::string from = adapters::win32::join_path(impl_->target_path, name);
        const std::string to = adapters::win32::join_path(impl_->backup_path, name);
        if (adapters::win32::is_directory(from)) {
          continue;  // Never recurse into subdirectories of an existing output.
        }
        const auto moved = adapters::win32::rename_path(from, to);
        if (!moved.ok()) {
          return moved.error();
        }
      }
      impl_->manifest.recovery_note =
          "原有输出已移动到备份目录，可手动恢复：" + impl_->backup_path;
    }
  }

  if (impl_->policy == ports::ExistingTargetPolicy::kMergeIntoTarget) {
    // Refuse BEFORE moving anything: if any name already exists, the whole run stops with a
    // conflict so the caller can report it, rather than half-committing.
    for (const ports::ManifestEntry& entry : impl_->manifest.entries) {
      const std::string destination =
          adapters::win32::join_path(impl_->target_path, entry.relative_name);
      if (adapters::win32::exists(destination)) {
        return core::Error::make(core::ErrorCode::kOutputConflict,
                                 "输出目录中已存在同名文件，未覆盖：" + entry.relative_name,
                                 destination);
      }
    }
  }

  const auto target_created = adapters::win32::create_directories(impl_->target_path);
  if (!target_created.ok()) {
    return target_created.error();
  }

  // Move each verified file.  This is NOT a transaction: the manifest records each
  // file's outcome so an interrupted commit is explainable.
  for (ports::ManifestEntry& entry : impl_->manifest.entries) {
    const std::string from = adapters::win32::join_path(impl_->staging_path, entry.relative_name);
    const std::string to = adapters::win32::join_path(impl_->target_path, entry.relative_name);
    const std::string parent = adapters::win32::parent_path(to);
    if (!parent.empty() && parent != impl_->target_path) {
      const auto created = adapters::win32::create_directories(parent);
      if (!created.ok()) {
        entry.stage = ports::ManifestStage::kFailed;
        entry.error = "无法创建子目录。";
        impl_->write_manifest();
        return created.error();
      }
    }

    const auto same_volume =
        adapters::win32::same_volume(impl_->staging_path, impl_->target_path);
    bool moved = false;
    if (same_volume.ok() && *same_volume) {
      moved = adapters::win32::rename_path(from, to).ok();
    }
    if (!moved) {
      // Cross-volume: copy, verify, then remove the source.  Never remove before verify.
      const auto copied = adapters::win32::copy_file_verified(from, to);
      if (!copied.ok()) {
        entry.stage = ports::ManifestStage::kFailed;
        entry.error = "复制到目标失败。";
        impl_->write_manifest();
        return copied.error();
      }
      (void)adapters::win32::remove_file(from);
    }
    entry.stage = ports::ManifestStage::kCommitted;
    impl_->write_manifest();
  }

  impl_->manifest.committed = true;
  // The final manifest lives BESIDE the output directory, not inside it: writing it into
  // the target would make it one more file in a directory whose contents are supposed to
  // be exactly the exported pages, which corrupts any later "did this run produce N files"
  // check and would be scanned as an asset on a re-run.
  const std::string final_manifest =
      adapters::win32::join_path(adapters::win32::parent_path(impl_->target_path),
                                 "." + adapters::win32::file_name(impl_->target_path) +
                                     ".manifest.json");
  const std::string json = manifest_to_json(impl_->manifest);
  const std::vector<std::uint8_t> bytes(json.begin(), json.end());
  const auto written = adapters::win32::write_file_atomic(final_manifest, bytes);
  if (!written.ok()) {
    return written.error();
  }
  impl_->manifest_path = final_manifest;

  // Staging is now empty of real files; remove only what this session created.
  (void)adapters::win32::remove_directory_tree(impl_->staging_path);
  impl_->finished = true;
  return core::make_ok();
}

void FileOutputService::rollback() {
  if (!impl_->begun) {
    return;
  }
  // Remove ONLY the staging directory this instance created.  The target and the backup
  // are deliberately left alone: the docs forbid destroying user data during cleanup.
  if (!impl_->staging_path.empty()) {
    (void)adapters::win32::remove_directory_tree(impl_->staging_path);
  }
  impl_->finished = true;
  impl_->begun = false;
}

const ports::OutputManifest& FileOutputService::manifest() const { return impl_->manifest; }

const std::string& FileOutputService::backup_path() const { return impl_->backup_path; }

const std::string& FileOutputService::manifest_path() const { return impl_->manifest_path; }

core::Result<RecoveryReport> inspect_interrupted_run(const std::string& utf8_manifest_path) {
  const auto bytes = adapters::win32::read_file(utf8_manifest_path);
  if (!bytes.ok()) {
    return bytes.error();
  }
  const std::string json(bytes->begin(), bytes->end());
  const auto parsed = manifest_from_json(json);
  if (!parsed.ok()) {
    return parsed.error();
  }

  RecoveryReport report;
  report.manifest_path = utf8_manifest_path;
  report.committed = parsed->committed;

  // Compare the manifest against the ACTUAL filesystem rather than trusting it.
  for (const ports::ManifestEntry& entry : parsed->entries) {
    const std::string target_file =
        adapters::win32::join_path(parsed->target_path, entry.relative_name);
    if (adapters::win32::is_file(target_file)) {
      report.committed_files.push_back(entry.relative_name);
    } else if (entry.stage == ports::ManifestStage::kCommitted) {
      // The manifest says committed but the file is gone.
      report.missing_files.push_back(entry.relative_name);
    }
  }

  if (adapters::win32::is_directory(parsed->staging_path)) {
    report.stale_staging.push_back(parsed->staging_path);
  }

  if (report.committed && report.missing_files.empty()) {
    report.recommendation = "该次导出已完成，无需恢复。";
  } else if (report.missing_files.empty() && report.committed_files.empty()) {
    report.recommendation =
        "该次导出未产生任何目标文件；可以安全地重新执行导出，暂存目录将被重新使用或清理。";
  } else if (!report.missing_files.empty()) {
    report.recommendation =
        "清单记录的文件与磁盘不符，请先核对上述缺失文件再决定是否重新导出。";
  } else {
    report.recommendation = "发现部分文件已提交；建议保留现有文件并重新导出到新目录。";
  }
  return report;
}

}  // namespace ccs::app

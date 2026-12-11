// File output: preflight, staging, verification, commit, backup, recovery.
//
// Every test runs against a REAL temporary directory tree under work/.  Nothing touches a
// user directory.  The behaviours verified here are the ones the docs call out as the
// legacy program's reliability gaps: silent overwrite, clearing output before work,
// deleting source data, and claiming success without producing files.
#include <algorithm>
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/file_output_service.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;
using ccs::adapters::win32::write_file_atomic;
using ccs::app::FileOutputService;
using ccs::app::inspect_interrupted_run;
using ccs::app::manifest_from_json;
using ccs::app::manifest_to_json;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/output_test"; }

// Wipe the whole test tree once per process, so a rerun never inherits a backup or
// staging directory from an earlier run.  Usage of a shared root is deliberate: it keeps
// every test's artefacts inspectable in one place after a failure.
struct RootReset {
  RootReset() {
    const std::string root = test_root();
    remove_directory_tree(root);
    create_directories(root);
  }
};

bool ensure_root() {
  static RootReset reset;
  (void)reset;
  return is_directory(test_root());
}

std::string make_dir(const std::string& name) {
  ensure_root();
  const std::string path = join_path(test_root(), name);
  remove_directory_tree(path);
  create_directories(path);
  return path;
}

void write_bytes(const std::string& path, const std::string& content) {
  const std::vector<std::uint8_t> bytes(content.begin(), content.end());
  write_file_atomic(path, bytes);
}

void write_bytes(const std::string& dir, const char* name, const std::string& content) {
  write_bytes(join_path(dir, name), content);
}

std::size_t count_files(const std::string& dir) {
  const auto entries = ccs::adapters::win32::list_directory_entries(dir);
  if (!entries.ok()) {
    return 0;
  }
  std::size_t count = 0;
  for (const std::string& name : *entries) {
    if (is_file(join_path(dir, name))) {
      ++count;
    }
  }
  return count;
}

}  // namespace

TEST_CASE("preflight rejects a target equal to the source") {
  FileOutputService service;
  const std::string source = make_dir("same_source");
  const auto report = service.preflight(source, source, 1024);
  CHECK(report.ok());
  if (!report.ok()) {
    return;
  }
  CHECK(!report->ok);
  CHECK(report->raw.source_equals_target);
  bool mentioned = false;
  for (const std::string& problem : report->problems) {
    if (problem.find("相同") != std::string::npos) {
      mentioned = true;
    }
  }
  CHECK(mentioned);
}

TEST_CASE("preflight rejects a target nested inside the source") {
  FileOutputService service;
  const std::string source = make_dir("nest_source");
  const std::string nested = join_path(source, "output");
  create_directories(nested);
  const auto report = service.preflight(source, nested, 1024);
  CHECK(report.ok());
  if (!report.ok()) {
    return;
  }
  CHECK(!report->ok);
  CHECK(report->raw.target_nested_in_source);
}

TEST_CASE("preflight rejects a source nested inside the target") {
  FileOutputService service;
  const std::string target = make_dir("nest_target");
  ensure_root();
  const std::string nested_source = join_path(target, "input");
  create_directories(nested_source);
  const auto report = service.preflight(nested_source, target, 1024);
  CHECK(report.ok());
  if (!report.ok()) {
    return;
  }
  CHECK(!report->ok);
  CHECK(report->raw.source_nested_in_target);
}

TEST_CASE("preflight accepts a sibling output directory") {
  FileOutputService service;
  const std::string source = make_dir("ok_source");
  ensure_root();
  const std::string target = join_path(test_root(), "ok_target");
  remove_directory_tree(target);
  const auto report = service.preflight(source, target, 1024);
  CHECK(report.ok());
  if (!report.ok()) {
    return;
  }
  CHECK(report->ok);
  CHECK(report->problems.empty());
}

TEST_CASE("preflight reports insufficient disk space instead of failing later") {
  FileOutputService service;
  const std::string source = make_dir("space_source");
  ensure_root();
  const std::string target = join_path(test_root(), "space_target");
  // Ask for an absurd amount: 1 PiB cannot fit.
  const auto report = service.preflight(source, target, 1ull << 50);
  CHECK(report.ok());
  if (!report.ok()) {
    return;
  }
  CHECK(!report->ok);
  bool mentioned = false;
  for (const std::string& problem : report->problems) {
    if (problem.find("空间") != std::string::npos) {
      mentioned = true;
    }
  }
  CHECK(mentioned);
}

TEST_CASE("output is staged, verified, then committed") {
  FileOutputService service;
  ensure_root();
  const std::string target = join_path(test_root(), "commit_target");
  remove_directory_tree(target);

  CHECK(service.begin(target, "job-1").ok());
  CHECK(!service.staging_path().empty());
  // The staging directory is a sibling, never inside the target.
  CHECK(service.staging_path().find(target) == std::string::npos);

  write_bytes(service.staging_path(), "001.png", "page-one");
  write_bytes(service.staging_path(), "002.png", "page-two");
  CHECK(service.note_written("001.png").ok());
  CHECK(service.note_written("002.png").ok());

  // Before commit the target must not exist yet: a partial directory that looks complete
  // is the failure mode the docs prohibit.
  CHECK(!is_directory(target));

  CHECK(service.verify().ok());
  CHECK(service.commit().ok());

  CHECK(is_directory(target));
  CHECK_EQ(count_files(target), std::size_t{2});
  CHECK(service.manifest().committed);
  // Staging is cleaned up after a successful commit.
  CHECK(!is_directory(service.staging_path()));
}

TEST_CASE("a commit without verification is refused") {
  FileOutputService service;
  ensure_root();
  const std::string target = join_path(test_root(), "noverify_target");
  remove_directory_tree(target);
  CHECK(service.begin(target, "job-nv").ok());
  write_bytes(service.staging_path(), "a.png", "x");
  CHECK(service.note_written("a.png").ok());
  // Skip verify(): commit must refuse rather than move unverified files.
  const auto committed = service.commit();
  CHECK(!committed.ok());
  CHECK(!is_directory(target));
  service.rollback();
}

TEST_CASE("an empty output is not treated as success") {
  FileOutputService service;
  ensure_root();
  const std::string target = join_path(test_root(), "empty_target");
  remove_directory_tree(target);
  CHECK(service.begin(target, "job-empty").ok());
  const auto verified = service.verify();
  CHECK(!verified.ok());
  if (!verified.ok()) {
    CHECK(verified.error().code == ccs::core::ErrorCode::kInvalidArgument);
  }
  service.rollback();
}

TEST_CASE("verification catches a staged file whose size changed") {
  FileOutputService service;
  ensure_root();
  const std::string target = join_path(test_root(), "tamper_target");
  remove_directory_tree(target);
  CHECK(service.begin(target, "job-tamper").ok());
  write_bytes(service.staging_path(), "a.png", "original");
  CHECK(service.note_written("a.png").ok());
  // Rewrite with different content after recording: verification must notice.
  write_bytes(service.staging_path(), "a.png", "changed-and-longer");
  const auto verified = service.verify();
  CHECK(!verified.ok());
  service.rollback();
  CHECK(!is_directory(target));
}

TEST_CASE("existing output is backed up rather than deleted") {
  FileOutputService service;
  ensure_root();
  const std::string target = join_path(test_root(), "backup_target");
  remove_directory_tree(target);
  create_directories(target);
  write_bytes(target, "old.png", "previous-run-output");

  CHECK(service.begin(target, "job-bk").ok());
  write_bytes(service.staging_path(), "new.png", "fresh-output");
  CHECK(service.note_written("new.png").ok());
  CHECK(service.verify().ok());
  CHECK(service.commit().ok());

  // The new file is in the target.
  CHECK(is_file(join_path(target, "new.png")));
  // The old file was preserved in the backup, not destroyed.
  CHECK(!is_file(join_path(target, "old.png")));
  CHECK(is_directory(service.backup_path()));
  CHECK(is_file(join_path(service.backup_path(), "old.png")));
}

TEST_CASE("merge mode keeps earlier artefacts instead of replacing them") {
  // The concrete defect this covers: exporting the cover canvas, then the unfold, then the
  // size report into one folder. The default policy treats the directory as owned by the
  // run, so the second export moved 封面.png into a backup and the third did the same again:
  // the user silently ended up with only the last artefact. Merge mode must instead keep
  // everything that is already there.
  ensure_root();
  const std::string target = join_path(test_root(), "merge_target");
  remove_directory_tree(target);
  create_directories(target);

  {
    FileOutputService first;
    CHECK(first
              .begin(target, "job-cover-1",
                     ccs::ports::ExistingTargetPolicy::kMergeIntoTarget)
              .ok());
    write_bytes(first.staging_path(), "封面.png", "canvas");
    CHECK(first.note_written("封面.png").ok());
    CHECK(first.verify().ok());
    CHECK(first.commit().ok());
  }

  {
    FileOutputService second;
    CHECK(second
              .begin(target, "job-cover-2",
                     ccs::ports::ExistingTargetPolicy::kMergeIntoTarget)
              .ok());
    write_bytes(second.staging_path(), "封面_展开图.png", "unfold");
    CHECK(second.note_written("封面_展开图.png").ok());
    CHECK(second.verify().ok());
    CHECK(second.commit().ok());
  }

  // BOTH artefacts survive, and nothing was shunted into a backup.
  CHECK(is_file(join_path(target, "封面.png")));
  CHECK(is_file(join_path(target, "封面_展开图.png")));
  CHECK(!is_directory(join_path(test_root(), ".merge_target.backup-job-cover-2")));
}

TEST_CASE("merge mode refuses a name that already exists instead of overwriting it") {
  ensure_root();
  const std::string target = join_path(test_root(), "merge_conflict");
  remove_directory_tree(target);
  create_directories(target);
  write_bytes(target, "封面.png", "the-users-existing-file");

  FileOutputService service;
  CHECK(service
            .begin(target, "job-dup",
                   ccs::ports::ExistingTargetPolicy::kMergeIntoTarget)
            .ok());
  write_bytes(service.staging_path(), "封面.png", "would-be-replacement");
  CHECK(service.note_written("封面.png").ok());
  CHECK(service.verify().ok());
  // Committing would overwrite, so it is refused with a conflict.
  const auto committed = service.commit();
  CHECK(!committed.ok());
  if (!committed.ok()) {
    CHECK(committed.error().code == ccs::core::ErrorCode::kOutputConflict);
  }
  // The existing file is untouched, and its content is still the original.
  CHECK(is_file(join_path(target, "封面.png")));
  const auto surviving = ccs::adapters::win32::read_file(join_path(target, "封面.png"));
  CHECK(surviving.ok());
  if (surviving.ok()) {
    const std::string text(surviving->begin(), surviving->end());
    CHECK_EQ(text, std::string("the-users-existing-file"));
  }
}

TEST_CASE("rollback removes only the staging area") {
  FileOutputService service;
  ensure_root();
  const std::string target = join_path(test_root(), "rollback_target");
  remove_directory_tree(target);
  create_directories(target);
  write_bytes(target, "untouched.png", "user-data");

  CHECK(service.begin(target, "job-rb").ok());
  const std::string staging = service.staging_path();
  write_bytes(staging, "partial.png", "half-written");
  service.rollback();

  CHECK(!is_directory(staging));
  // Crucially the existing user file is still there: rollback must not clean the target.
  CHECK(is_file(join_path(target, "untouched.png")));
}

TEST_CASE("copying a source file into staging is hash-verified") {
  FileOutputService service;
  const std::string source = make_dir("copy_source");
  const std::string source_file = join_path(source, "original.png");
  write_bytes(source_file, "the exact bytes");

  ensure_root();
  const std::string target = join_path(test_root(), "copy_target");
  remove_directory_tree(target);
  CHECK(service.begin(target, "job-cp").ok());
  CHECK(service.note_copied("copied.png", source_file).ok());
  CHECK(service.verify().ok());
  CHECK(service.commit().ok());

  CHECK(is_file(join_path(target, "copied.png")));
  // The source is untouched: copying never removes the input.
  CHECK(is_file(source_file));
}

TEST_CASE("the manifest round-trips through JSON") {
  ccs::ports::OutputManifest manifest;
  manifest.schema_version = 1;
  manifest.job_id = "job-9";
  manifest.controlled_root = "C:/work/.out.staging-job-9";
  manifest.target_path = "C:/work/out";
  manifest.staging_path = "C:/work/.out.staging-job-9";
  manifest.backup_path = "C:/work/.out.backup-job-9";
  manifest.committed = true;
  manifest.recovery_note = "备份保留在 .out.backup-job-9";
  manifest.entries.push_back({"001.png", ccs::ports::ManifestStage::kCommitted, 100, ""});
  manifest.entries.push_back({"002.png", ccs::ports::ManifestStage::kFailed, 0, "写入失败"});

  const std::string json = manifest_to_json(manifest);
  const auto parsed = manifest_from_json(json);
  CHECK(parsed.ok());
  if (!parsed.ok()) {
    return;
  }
  CHECK_EQ(parsed->job_id, std::string("job-9"));
  CHECK(parsed->committed);
  CHECK_EQ(parsed->entries.size(), std::size_t{2});
  CHECK(parsed->entries[0].stage == ccs::ports::ManifestStage::kCommitted);
  CHECK(parsed->entries[1].stage == ccs::ports::ManifestStage::kFailed);
  CHECK_EQ(parsed->entries[1].error, std::string("写入失败"));
}

TEST_CASE("an invalid manifest is rejected rather than half-read") {
  const auto parsed = manifest_from_json("not json at all");
  CHECK(!parsed.ok());
  const auto parsed2 = manifest_from_json("[]");
  CHECK(!parsed2.ok());
}

TEST_CASE("recovery reports the real filesystem state, not just the manifest") {
  FileOutputService service;
  ensure_root();
  const std::string target = join_path(test_root(), "recovery_target");
  remove_directory_tree(target);
  CHECK(service.begin(target, "job-rec").ok());
  write_bytes(service.staging_path(), "a.png", "content-a");
  CHECK(service.note_written("a.png").ok());
  CHECK(service.verify().ok());
  CHECK(service.commit().ok());

  // The manifest lives beside the output directory, not inside it.
  CHECK(!service.manifest_path().empty());
  const std::string manifest_path = service.manifest_path();
  CHECK(is_file(manifest_path));

  const auto report = inspect_interrupted_run(manifest_path);
  CHECK(report.ok());
  if (!report.ok()) {
    return;
  }
  CHECK(report->committed);
  CHECK_EQ(report->committed_files.size(), std::size_t{1});
  CHECK(report->missing_files.empty());
}

TEST_CASE("recovery flags a manifest whose files are gone") {
  // Simulate a run whose manifest claims success but whose output was later removed.
  ensure_root();
  const std::string target = join_path(test_root(), "lost_target");
  remove_directory_tree(target);
  create_directories(target);

  ccs::ports::OutputManifest manifest;
  manifest.job_id = "job-lost";
  manifest.target_path = target;
  manifest.staging_path = join_path(test_root(), "lost_staging");
  manifest.committed = true;
  manifest.entries.push_back({"gone.png", ccs::ports::ManifestStage::kCommitted, 10, ""});

  const std::string manifest_path = join_path(target, "manifest.json");
  write_bytes(manifest_path, manifest_to_json(manifest));

  const auto report = inspect_interrupted_run(manifest_path);
  CHECK(report.ok());
  if (!report.ok()) {
    return;
  }
  CHECK_EQ(report->missing_files.size(), std::size_t{1});
  // The recommendation must tell the user, not silently claim everything is fine.
  CHECK(report->recommendation.find("不符") != std::string::npos ||
        report->recommendation.find("缺失") != std::string::npos);
}

CCS_TEST_MAIN()

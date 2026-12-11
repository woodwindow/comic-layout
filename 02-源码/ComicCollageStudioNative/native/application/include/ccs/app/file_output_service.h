// File output service: preflight, staging, manifest, commit and backup.
//
// The reliability rules from 02-系统架构与模块边界.md §7 and 01-功能规格与兼容基线.md §8:
//
//   * preflight rejects source==target, nesting, and filesystem conflicts BEFORE any
//     work starts, instead of discovering them halfway through;
//   * output is produced in a staging directory on the TARGET volume and only moved into
//     place after each file is verified, so a crash cannot leave a directory that looks
//     complete but is not;
//   * an existing output is preserved as a tracked backup rather than deleted silently;
//   * a multi-file operation is never described as atomic -- the manifest records each
//     file's stage so an interrupted run can be explained and recovered.
#ifndef CCS_APP_FILE_OUTPUT_SERVICE_H_
#define CCS_APP_FILE_OUTPUT_SERVICE_H_

#include <memory>
#include <string>
#include <vector>

#include "ccs/core/result.h"
#include "ccs/ports/file_output.h"

namespace ccs::app {

// Preflight outcome with a user-facing explanation for each problem found.
struct PreflightReport {
  bool ok = false;
  std::vector<std::string> problems;   // blocking
  std::vector<std::string> warnings;   // non-blocking but worth showing
  ports::OutputPreflight raw;
};

// Manifest persistence: written next to the output so an interrupted run is diagnosable.
[[nodiscard]] std::string manifest_to_json(const ports::OutputManifest& manifest);
[[nodiscard]] core::Result<ports::OutputManifest> manifest_from_json(const std::string& json);

// The output service.
//
// One instance per operation: the staging root it creates is removed on rollback and
// verified on commit.  Only staging areas this class created are ever deleted, which is
// what keeps "clean up" from touching user data.
class FileOutputService {
 public:
  FileOutputService();
  ~FileOutputService();

  FileOutputService(const FileOutputService&) = delete;
  FileOutputService& operator=(const FileOutputService&) = delete;

  // Check an intended output before starting work.
  [[nodiscard]] core::Result<PreflightReport> preflight(const std::string& utf8_source,
                                                       const std::string& utf8_target,
                                                       std::uint64_t estimated_bytes);

  // Begin a staged write into `utf8_target`.  Output files are written under
  // staging_path() using their final relative names.
  //
  // `policy` decides what happens to content already in the target at commit time; see
  // ExistingTargetPolicy. The default keeps the historical "this export owns the
  // directory" behaviour, which is what a page set wants.
  [[nodiscard]] core::Result<void> begin(
      const std::string& utf8_target, const std::string& job_id,
      ports::ExistingTargetPolicy policy = ports::ExistingTargetPolicy::kBackupWholeTarget);

  [[nodiscard]] const std::string& staging_path() const;

  // Record a file that was written into staging.
  [[nodiscard]] core::Result<void> note_written(const std::string& relative_name);
  // Record a file that was produced by copying an existing source (hashing it).
  [[nodiscard]] core::Result<void> note_copied(const std::string& relative_name,
                                              const std::string& source_path);

  // Verify every staged file exists and matches its recorded size.
  [[nodiscard]] core::Result<void> verify();
  // Move verified files into the target, backing up existing ones.
  [[nodiscard]] core::Result<void> commit();
  // Abandon: remove only the staging area this instance created.
  void rollback();

  [[nodiscard]] const ports::OutputManifest& manifest() const;

  // Where the backup of pre-existing output went, when one was made.
  [[nodiscard]] const std::string& backup_path() const;

  // Absolute path of the manifest written on commit, beside the output directory.
  [[nodiscard]] const std::string& manifest_path() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Recover an interrupted run from its manifest: report what state the filesystem is
// actually in relative to what the manifest expected.  Never deletes anything outside a
// staging area this application created.
struct RecoveryReport {
  std::string manifest_path;
  bool committed = false;
  std::vector<std::string> committed_files;
  std::vector<std::string> missing_files;
  std::vector<std::string> stale_staging;
  std::string recommendation;
};

[[nodiscard]] core::Result<RecoveryReport> inspect_interrupted_run(const std::string& utf8_manifest_path);

}  // namespace ccs::app

#endif  // CCS_APP_FILE_OUTPUT_SERVICE_H_

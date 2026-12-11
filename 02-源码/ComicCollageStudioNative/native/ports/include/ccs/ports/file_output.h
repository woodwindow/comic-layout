// File output port: preflight, staging, manifest, commit and recovery.
//
// The development docs require output to be produced in a staging directory and only
// committed after verification, because a partially written directory that looks
// complete is worse than a clear failure.  They also require that a multi-file
// operation is never described as atomic.
#ifndef CCS_PORTS_FILE_OUTPUT_H_
#define CCS_PORTS_FILE_OUTPUT_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ccs/core/result.h"

namespace ccs::ports {

// Directory authorisation.  Paths are never taken from the frontend directly: the
// host grants an opaque id after a native folder dialog, and every operation is
// validated against that grant.
struct DirectoryGrant {
  std::string grant_id;
  std::string utf8_path;
};

struct FileEntryInfo {
  std::string relative_name;
  std::uint64_t size_bytes = 0;
  std::int64_t modified_ticks = 0;
  std::int64_t created_ticks = 0;
  bool is_directory = false;
};

// Preflight findings for an output request.  Every one of these is a documented
// failure mode that the legacy program either ignored or discovered too late.
struct OutputPreflight {
  bool source_equals_target = false;
  bool source_nested_in_target = false;
  bool target_nested_in_source = false;
  bool target_missing = false;
  bool target_writable = false;
  bool enough_space = false;
  // Existing files that would be overwritten.
  std::vector<std::string> conflicting_files;
  std::uint64_t available_bytes = 0;
  std::uint64_t required_bytes_estimate = 0;
};

// Where a logical output file lives during and after the operation.
enum class ManifestStage : std::uint8_t {
  kPlanned,
  kWrittenToStaging,
  kVerified,
  kCommitted,
  kBackedUp,
  kFailed,
};

struct ManifestEntry {
  std::string relative_name;
  ManifestStage stage = ManifestStage::kPlanned;
  std::uint64_t bytes_written = 0;
  std::string error;
};

// Written beside the output so an interrupted run can be explained and recovered.
struct OutputManifest {
  int schema_version = 1;
  std::string job_id;
  std::string controlled_root;   // the staging root this manifest owns
  std::string target_path;
  std::string staging_path;
  std::string backup_path;
  std::vector<ManifestEntry> entries;
  bool committed = false;
  std::string recovery_note;
};

// What commit() does with content already in the target directory.
//
// The default is kBackupWholeTarget: an export owns the directory, so a previous run's
// output is preserved in a sibling backup rather than allowed to mix with the new files.
// That is right for a page set ("this directory now holds exactly these canvases").
//
// It is wrong for artefacts that are MEANT to coexist: exporting the cover canvas, then the
// unfold, then the size report into one folder used to move each previous result out to a
// backup, so the folder ended up holding only the last one and the user silently lost the
// earlier files. Such a run declares kMergeIntoTarget, which refuses to overwrite a name
// that already exists (reported as a conflict, never a silent replacement).
enum class ExistingTargetPolicy : std::uint8_t {
  kBackupWholeTarget = 0,
  kMergeIntoTarget,
};

// Enumerates a directory one level deep, with the metadata the sort rules need.
class IDirectoryLister {
 public:
  virtual ~IDirectoryLister() = default;
  [[nodiscard]] virtual core::Result<std::vector<FileEntryInfo>> list(
      const std::string& utf8_path) = 0;
};

// Owns one staging area and the commit step.
class IOutputSession {
 public:
  virtual ~IOutputSession() = default;

  // Absolute path of the staging directory.  Adapters write here.
  [[nodiscard]] virtual const std::string& staging_path() const = 0;

  // Record that a file was produced in staging.
  [[nodiscard]] virtual core::Result<void> note_written(const std::string& relative_name,
                                                       std::uint64_t bytes) = 0;

  // Verify staged files exist with the recorded sizes.
  [[nodiscard]] virtual core::Result<void> verify() = 0;

  // Move verified files into the target, backing up anything already there.
  [[nodiscard]] virtual core::Result<void> commit() = 0;

  // Abandon the session, removing only files this session created.
  virtual void rollback() = 0;

  [[nodiscard]] virtual const OutputManifest& manifest() const = 0;
};

class IFileOutput {
 public:
  virtual ~IFileOutput() = default;

  [[nodiscard]] virtual core::Result<OutputPreflight> preflight(
      const std::string& utf8_source, const std::string& utf8_target,
      std::uint64_t estimated_bytes) = 0;

  // Create a staging area on the same volume as the target so the commit is a rename
  // where possible, and a copy+verify+delete where it is not.
  [[nodiscard]] virtual core::Result<std::unique_ptr<IOutputSession>> begin_session(
      const std::string& utf8_target, const std::string& job_id) = 0;

  // Read a manifest left behind by an interrupted run.
  [[nodiscard]] virtual core::Result<OutputManifest> read_manifest(const std::string& utf8_path) = 0;
};

}  // namespace ccs::ports

#endif  // CCS_PORTS_FILE_OUTPUT_H_

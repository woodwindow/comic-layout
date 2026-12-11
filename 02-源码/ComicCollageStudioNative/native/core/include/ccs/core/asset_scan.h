// Asset scanning policy.
//
// The legacy program does NOT use one scan rule: each workspace has its own
// extension list and sort order, and the development docs single this out as a
// thing that must be preserved rather than unified.  Measured from the source:
//
//   * general scan (collage, split, PDF, batch):
//       .png .jpg .jpeg .bmp .webp .tif .tiff      natural sort
//   * image selector (_selector_scan_task):
//       .png .jpg .jpeg .bmp .gif .tiff .webp      plain lowercase byte sort
//       -- contains .gif, does NOT contain .tif, and is NOT natural
//   * sort/rename drag mode (_scan_source_folder_task):
//       general list, but os.listdir order (filesystem order, not reproducible)
//   * final tidy: scans directories whose name contains "temp"
//
// These differences are expressed as explicit policies here so a shared
// implementation cannot silently collapse them.
#ifndef CCS_CORE_ASSET_SCAN_H_
#define CCS_CORE_ASSET_SCAN_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ccs/core/result.h"

namespace ccs::core {

// Which workspace's rule to apply.
enum class ScanPolicy : std::uint8_t {
  // .png .jpg .jpeg .bmp .webp .tif .tiff, natural sort.  Collage, split, PDF,
  // batch pipeline.
  kGeneralNatural,
  // .png .jpg .jpeg .bmp .gif .tiff .webp, lowercase byte sort.  Image selector.
  kImageSelector,
  // General extension list, filesystem enumeration order preserved as given.
  // The sort/rename workspace's "drag" mode used this; the order is recorded once
  // and reused rather than re-derived.
  kGeneralFilesystemOrder,
};

// Name of the policy, for logs and the differences report.
[[nodiscard]] const char* scan_policy_name(ScanPolicy policy) noexcept;

// The extension list for a policy, lowercase, including the leading dot.
[[nodiscard]] std::vector<std::string_view> scan_extensions(ScanPolicy policy);

// True when a file name has an extension the policy accepts.  Case-insensitive,
// matching `path.suffix.lower() in SUPPORTED_EXT`.
[[nodiscard]] bool scan_accepts_name(ScanPolicy policy, std::string_view file_name);

// A discovered file, before it becomes an asset.
struct ScannedFile {
  std::string relative_name;  // file name only, no directory
  std::string full_path;      // as enumerated
  std::uint64_t size_bytes = 0;
  // Modification time in 100 ns ticks since the Windows epoch (1601-01-01), so the
  // "sort by modification date" rule can reproduce the legacy ordering without
  // floating point comparisons losing ties.
  std::int64_t modified_ticks = 0;
  std::int64_t created_ticks = 0;
  std::uint32_t sequence = 0;  // enumeration order, for the filesystem-order policy
};

// Sort the scanned files according to the policy.
//
// kGeneralNatural and kImageSelector both sort; kGeneralFilesystemOrder preserves
// the incoming `sequence` so the first scan defines the order for the session.
[[nodiscard]] std::vector<ScannedFile> sort_scanned_files(ScanPolicy policy,
                                                          std::vector<ScannedFile> files);

// The sort/rename workspace's own ordering rules.  These are separate from the
// scan order because the user can re-sort after scanning.
enum class SortField : std::uint8_t { kName, kModified, kSize, kCreated, kType };

[[nodiscard]] const char* sort_field_name(SortField field) noexcept;

// Apply the legacy _sorted() rule.  Stable, so equal keys keep the prior order,
// which is what Python's list.sort does.
[[nodiscard]] std::vector<ScannedFile> sort_by_field(std::vector<ScannedFile> files,
                                                     SortField field, bool descending);

// The directory-name test for the final tidy workspace: "temp" in name.casefold().
[[nodiscard]] bool is_temp_candidate(std::string_view directory_name);

}  // namespace ccs::core

#endif  // CCS_CORE_ASSET_SCAN_H_

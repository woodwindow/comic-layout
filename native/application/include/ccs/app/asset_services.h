// Asset workspace services: scan, sort/rename, image selection, splitting.
//
// The three "asset" workspaces share a scan and differ in policy.  Each service here is
// pure application logic over the ports, so the rules are testable without a window and
// the same code serves the interactive UI and the batch pipeline.
//
// The per-workspace differences are NOT unified (see core/asset_scan.h and
// COMPATIBILITY_DIFFS.md): the image selector includes .gif and excludes .tif and sorts by
// lowercased bytes, while the general scan is natural-ordered.
#ifndef CCS_APP_ASSET_SERVICES_H_
#define CCS_APP_ASSET_SERVICES_H_

#include <cstdint>
#include <string>
#include <vector>

#include "ccs/core/asset_scan.h"
#include "ccs/core/recipe.h"
#include "ccs/core/result.h"

namespace ccs::app {

// One asset after scanning.
struct ScannedAsset {
  std::string full_path;
  std::string display_name;
  std::int32_t width = 0;
  std::int32_t height = 0;
  bool is_landscape = false;   // width > height, the only rule the legacy code uses
  std::uint64_t size_bytes = 0;
  std::int64_t modified_ticks = 0;
  std::int64_t created_ticks = 0;
};

// Scan a directory with a policy.  `probe` supplies dimensions; a file whose probe fails
// is reported rather than silently dropped, so the UI can show why it was excluded.
struct ScanOutcome {
  std::vector<ScannedAsset> assets;
  std::vector<std::string> skipped;  // "name: reason"
};

using DimensionProbe = core::Result<std::pair<std::int32_t, std::int32_t>> (*)(
    void* context, const std::string& utf8_path);

struct ScanRequest {
  std::string utf8_folder;
  core::ScanPolicy policy = core::ScanPolicy::kGeneralNatural;
  // When false, dimensions are not probed (fast listing for the sort workspace).
  bool probe_dimensions = false;
  void* probe_context = nullptr;
  DimensionProbe probe = nullptr;
};

[[nodiscard]] core::Result<ScanOutcome> scan_folder(const ScanRequest& request);

// ---- sort / rename export -------------------------------------------------

struct SortExportPlan {
  // Ordered source paths; index 0 becomes file number `start_number`.
  std::vector<std::string> ordered_sources;
  std::vector<std::string> output_names;   // e.g. "001.png"
  std::vector<std::string> conflicts;      // output names colliding with each other
};

// Build the copy plan for a sort/rename export.
//
// Legacy rule: copy (never rename in place) with `index:0{digits}d` + the original
// extension, numbering from `start_number`.  Duplicate output names are reported as
// conflicts rather than silently overwriting, which is a documented reliability change.
[[nodiscard]] core::Result<SortExportPlan> plan_sort_export(
    const std::vector<std::string>& ordered_sources, std::int32_t digits,
    std::int32_t start_number);

// ---- image selection -----------------------------------------------------

struct SelectionItem {
  std::string full_path;
  std::string display_name;
  bool is_landscape = false;
  bool selected = false;
};

struct SelectionExportPlan {
  // Every asset is copied; only the selected ones get the `_00` suffix.
  std::vector<std::pair<std::string, std::string>> copies;  // source -> output name
  std::vector<std::string> conflicts;
  std::int32_t selected_count = 0;
  std::int32_t landscape_count = 0;
};

// Build the copy plan for the image-selector export.
//
// Legacy: all images are copied; a SELECTED image becomes `stem_00.ext`, everything else
// keeps its name.  Landscape images are never selectable but are still copied.
[[nodiscard]] core::Result<SelectionExportPlan> plan_selection_export(
    const std::vector<SelectionItem>& items);

// Output name for one selection item, or the original name when not selected.
[[nodiscard]] std::string selection_output_name(const std::string& display_name, bool selected);

// ---- splitting -----------------------------------------------------------

enum class SplitDirection : std::uint8_t {
  // 日漫: left half becomes _01, right half _02.
  kJapanese,
  // 国漫: right half becomes _01, left half _02.
  kChinese,
};

struct SplitItem {
  std::string source_path;
  std::int32_t width = 0;
  std::int32_t height = 0;
};

struct SplitDecision {
  std::string source_path;
  // Empty when the image is copied unchanged (not landscape).
  bool split = false;
  // 0-based source crop for the left and right halves.
  std::int32_t mid_x = 0;
  std::string left_output_name;
  std::string right_output_name;
  // Name used when the image is copied whole.
  std::string copy_output_name;
};

// Decide what splitting does with each image.
//
// Legacy: `width > height` splits at `mid = width // 2`; the right half is one pixel wider
// for odd widths.  Non-landscape images are copied byte-for-byte, not re-encoded.
[[nodiscard]] core::Result<std::vector<SplitDecision>> plan_split(
    const std::vector<SplitItem>& items, SplitDirection direction);

}  // namespace ccs::app

#endif  // CCS_APP_ASSET_SERVICES_H_

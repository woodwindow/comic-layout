// Export operations: the actual work behind jobs.start.
//
// Each operation here produces real files through the real adapters, inside a staged
// output session so a failure cannot leave a directory that looks complete.  They are
// written as plain functions taking a progress sink and a cancel token, so the job manager
// can run them on a worker with no knowledge of what they do.
//
// Every operation is bounded and cancellable: they poll the token between items, which is
// the granularity the docs ask for (never per pixel).
#ifndef CCS_APP_EXPORT_SERVICES_H_
#define CCS_APP_EXPORT_SERVICES_H_

#include <cstdint>
#include <optional>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "ccs/app/asset_services.h"
#include "ccs/app/job_manager.h"
#include "ccs/core/imposition.h"
#include "ccs/core/recipe.h"
#include "ccs/core/result.h"
namespace ccs::app {

// Progress sink used by the exporters.  `total` may be -1 when unknown.
using ProgressSink = std::function<void(const std::string& phase, std::int64_t completed,
                                        std::int64_t total)>;

// Result of a completed export.
struct ExportSummary {
  std::vector<std::string> produced_names;  // relative to the output directory
  std::int32_t pages_written = 0;
  std::vector<std::string> warnings;
};

// ---- 排序命名: copy with sequential names ---------------------------------

struct SortExportRequest {
  std::vector<std::string> ordered_sources;  // in final order
  std::string utf8_output_dir;
  std::int32_t digits = 3;
  std::int32_t start_number = 1;
  // When true, unselected items go to a separate subdirectory with its own numbering.
  bool separate_unselected = false;
  std::vector<std::string> unselected_sources;
};

[[nodiscard]] core::Result<ExportSummary> export_sort(const SortExportRequest& request,
                                                     ProgressSink progress,
                                                     const CancelToken& cancel);

// ---- 图片选取: copy everything, suffix the selection ----------------------

struct SelectionExportRequest {
  std::vector<SelectionItem> items;
  std::string utf8_output_dir;
};

[[nodiscard]] core::Result<ExportSummary> export_selection(const SelectionExportRequest& request,
                                                          ProgressSink progress,
                                                          const CancelToken& cancel);

// ---- 自动分割: split landscape, copy the rest -----------------------------

struct SplitExportRequest {
  std::vector<SplitItem> items;
  std::string utf8_output_dir;
  SplitDirection direction = SplitDirection::kJapanese;
  // Batch pipeline behaviour: always left _01 / right _02 and no EXIF correction.
  bool batch_compatible = false;
};

[[nodiscard]] core::Result<std::pair<std::int32_t, std::int32_t>> probe_split_dimensions(
    const std::string& path, bool batch_compatible);

[[nodiscard]] core::Result<ExportSummary> export_split(const SplitExportRequest& request,
                                                      ProgressSink progress,
                                                      const CancelToken& cancel);

// ---- 漫画拼贴: render every canvas ----------------------------------------

struct ImageSourceStamp {
  std::uint64_t size_bytes = 0;
  std::int64_t modified_ticks = 0;
  std::int64_t created_ticks = 0;

  friend bool operator==(const ImageSourceStamp&, const ImageSourceStamp&) = default;
};

[[nodiscard]] core::Result<ImageSourceStamp> capture_image_stamp(const std::string& path);
[[nodiscard]] core::Result<void> verify_image_stamp(const std::string& path,
                                                     const ImageSourceStamp& expected);

struct CollageExportRequest {
  std::vector<std::string> asset_paths;  // input order; page numbers derive from this
  std::string utf8_output_dir;
  core::CollageRecipe recipe;
  // Renders at reduced resolution when > 0 (used only by tests and previews).
  std::int32_t render_long_edge = 0;
  bool batch_compatible = false;
  std::vector<core::PageOptions> page_options;
  std::optional<core::ImpositionResult> imposition;
  std::vector<ImageSourceStamp> source_stamps;
  // The plan this export was authorised against. Recorded in the run manifest so a
  // finished directory can be traced back to the exact plan the user previewed; an empty
  // id means "no plan" and is only used by the batch pipeline's internal calls.
  std::string plan_id;
  std::int32_t plan_version = 0;
};

struct CollageExportSummary {
  ExportSummary summary;
  // The legacy serial_number.json content, when the mapping was written.
  std::string serial_mapping_json;
  std::int32_t canvas_count = 0;
  std::vector<std::string> group_dirs_written;  // "a组" / "b组" when single-page printing
};

[[nodiscard]] core::Result<CollageExportSummary> export_collage(
    const CollageExportRequest& request, ProgressSink progress, const CancelToken& cancel);

// ---- 工具箱: image <-> PDF -----------------------------------------------

struct ImagesToPdfRequest {
  std::vector<std::string> image_paths;
  std::string utf8_output_file;
  double fallback_dpi = 72.0;
  // When true, grouped "a组"/"b组" subdirectories produce one PDF each.
  bool split_groups = false;
  // Preserve files from other calls that share this output directory.
  bool merge_into_target = false;
};

[[nodiscard]] core::Result<ExportSummary> export_images_to_pdf(const ImagesToPdfRequest& request,
                                                              ProgressSink progress,
                                                              const CancelToken& cancel);

struct PdfToImagesRequest {
  std::string utf8_pdf_path;
  std::string utf8_output_dir;
  std::int32_t dpi = 300;
  // Naming style for the page images.
  bool stem_prefixed = false;
  bool merge_into_target = false;
};

[[nodiscard]] core::Result<ExportSummary> export_pdf_to_images(const PdfToImagesRequest& request,
                                                               ProgressSink progress,
                                                               const CancelToken& cancel);

}  // namespace ccs::app

#endif  // CCS_APP_EXPORT_SERVICES_H_

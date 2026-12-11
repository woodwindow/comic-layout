// Cover planning: regions, the full unfold image, and the canvas window.
//
// Port of cover_engine.render_cover's geometry.  The critical rule, called out in
// the development docs, is that the full unfold image and the canvas are two
// independent objects:
//
//   * the unfold image is built at its natural size and is never scaled down to
//     fit the canvas;
//   * the canvas acts purely as a window, copying only the intersecting part;
//   * therefore the unfold can be wider than the canvas, the centring offset can be
//     negative, and "export full unfold" still contains everything.
//
// Getting this wrong (shrinking the unfold to fit) is the single easiest way to
// break the cover feature while still producing a plausible-looking image.
#ifndef CCS_CORE_COVER_H_
#define CCS_CORE_COVER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ccs/core/layout.h"
#include "ccs/core/paper.h"
#include "ccs/core/result.h"

namespace ccs::core {

enum class CoverMode : std::uint8_t {
  // One flat unfold: left flap, left cover, spine, right cover, right flap.
  kNormal,
  // 拼贴封面: two combinations, left (flap+cover+spine) and right (spine+cover+flap),
  // stacked for the single-canvas output or exported as two canvases.
  kPuzzle,
};

// The five user-supplied images.
enum class CoverRegion : std::uint8_t {
  kLeftFlap,
  kLeftCover,
  kSpine,
  kRightCover,
  kRightFlap,
};

[[nodiscard]] const char* cover_region_key(CoverRegion region) noexcept;

struct CoverSettings {
  std::string canvas_paper = "A4";
  std::string book_paper = "A4";
  // Landscape book: cover is short-edge tall and half the long edge wide.
  bool book_landscape = true;
  bool show_flap = true;
  double spine_width_mm = 10.0;
  int dpi = 300;
  CoverMode mode = CoverMode::kNormal;
  // Puzzle + double export: two separate canvases instead of one stacked preview.
  bool double_export = false;
  bool show_guides = false;       // preview overlay only
  bool crop_marks = false;        // dashed marks ARE written into the canvas
  bool hide_horizontal_crop_marks = false;
  // Spine colour used when no spine image is supplied.  "#rrggbb".
  std::string spine_color = "#cccccc";
};

// One image placement inside a composed image (unfold or combination).
struct CoverPlacement {
  CoverRegion slot = CoverRegion::kLeftCover;
  // True when no image was supplied for this region; the renderer paints the
  // region's background colour instead (white for covers/flaps, spine_color for
  // the spine).
  bool background_only = false;
  // The region rectangle this image belongs to, inside the composite.
  PixelRect target;
  // Contain-fit size and position of the image itself, centred in `target`.
  PixelRect fitted;
};

// A composed image: either the full unfold, or one half of a puzzle cover.
struct CoverComposite {
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::vector<CoverPlacement> placements;
  // Colour of the spine when no spine image exists, as 0xRRGGBB.
  std::uint32_t spine_color_rgb = 0xCCCCCC;
  bool draws_spine_color = false;
};

// One paste operation into a canvas: where the composite lands and which part of
// it survives the canvas boundary.
struct PasteWindow {
  // Which composite from CoverPlan::composites is pasted.
  std::size_t composite_index = 0;
  // Centring offset of the composite inside the canvas.  NEGATIVE is normal: a
  // wrapped cover unfold is wider than the canvas.
  std::int32_t offset_x = 0;
  std::int32_t offset_y = 0;
  // Intersection in canvas coordinates, half-open.
  PixelRect visible;
  // Corresponding region inside the composite.
  PixelRect source;
};

// One exported canvas.  Normal and puzzle-double modes have one window per canvas;
// puzzle single-canvas mode has two (left combination on top, right on the bottom).
struct CoverPage {
  std::int32_t canvas_width = 0;
  std::int32_t canvas_height = 0;
  std::vector<PasteWindow> windows;
};

// A dashed line drawn into the canvas output (not a preview overlay).
struct CropMarkLine {
  std::int32_t x1 = 0;
  std::int32_t y1 = 0;
  std::int32_t x2 = 0;
  std::int32_t y2 = 0;
};

struct CoverPlan {
  CoverPixelGeometry pixels;

  // Geometry in millimetres, for the UI readout and the size export.
  CoverBookGeometry geometry_mm;

  // The full unfold image (normal mode) or the two combinations (puzzle mode).
  // In normal mode ``composites`` has exactly one entry.
  std::vector<CoverComposite> composites;

  // Exported canvases: 1 normally, 2 in puzzle+double mode.
  std::vector<CoverPage> pages;

  // Guide lines for the preview overlay, in canvas coordinates.
  std::vector<CropMarkLine> guide_lines;
  // Dashed crop marks actually painted into each canvas page.
  std::vector<std::vector<CropMarkLine>> page_crop_marks;

  std::string info_text;
};

// Sizes supplied by the caller so the core never decodes an image.
struct CoverImageSize {
  CoverRegion region = CoverRegion::kLeftCover;
  bool present = false;
  std::int32_t width = 0;
  std::int32_t height = 0;
};

[[nodiscard]] Result<CoverPlan> plan_cover(const CoverSettings& settings,
                                          const std::vector<CoverImageSize>& images);

// Parse "#rrggbb" into 0xRRGGBB.  Invalid text falls back to the legacy default
// 0xCCCCCC rather than throwing, matching the legacy `or "#cccccc"` fallback.
[[nodiscard]] std::uint32_t parse_color_rgb(const std::string& text) noexcept;

// The legacy size-info export text, so the "导出区域尺寸信息" button keeps its
// exact historical format.
[[nodiscard]] std::string cover_sizes_text(const CoverPixelGeometry& pixels);

}  // namespace ccs::core

#endif  // CCS_CORE_COVER_H_

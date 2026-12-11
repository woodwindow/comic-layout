// Layout planning: turn logical pages into concrete pixel placements.
//
// This is the port of collage_engine.CollageEngine.generate_image's arithmetic.
// Everything here is a pure function of (recipe, canvas size, asset sizes) so the
// planner can be tested without decoding a single image, and so preview and export
// can consume the exact same immutable plan.
//
// Coordinates are top-left origin, half-open rectangles (x, x+w) / (y, y+h), in
// output pixels.  "Pixels", not DIPs: the Direct2D renderer is required to work in
// pixel units so the 96-DPI logical coordinate system cannot scale the legacy
// geometry a second time.
#ifndef CCS_CORE_LAYOUT_H_
#define CCS_CORE_LAYOUT_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ccs/core/imposition.h"
#include "ccs/core/paper.h"
#include "ccs/core/recipe.h"
#include "ccs/core/result.h"

namespace ccs::core {

// Half-open integer rectangle in canvas pixels: [x, x+w) x [y, y+h).
struct PixelRect {
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::int32_t width = 0;
  std::int32_t height = 0;

  [[nodiscard]] std::int32_t right() const noexcept { return x + width; }
  [[nodiscard]] std::int32_t bottom() const noexcept { return y + height; }
  [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }

  friend bool operator==(const PixelRect&, const PixelRect&) = default;
};

// A rectangle in *source pixel* space, as a continuous interval.
//
// Pillow's ImageOps.fit hands resize a floating point crop box and the resampler
// maps output pixel centres through it, so the legacy cover-crop window genuinely
// has fractional edges.  Rounding it to integers would move the sampled window by
// up to a pixel and change the output, so the fractional value is preserved here
// and the renderer is expected to consume it as a float box.
struct SourceBox {
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;

  friend bool operator==(const SourceBox&, const SourceBox&) = default;
};

// How a source image is mapped into its destination rectangle.
enum class FitMode : std::uint8_t {
  // Legacy ImageOps.fit: scale to cover, centre-crop the overflow.  Ordinary
  // pages use this.
  kCoverCrop,
  // Legacy load_special: scale to contain, centre inside the region, no crop.
  // Pages whose file name contains "_" use this.
  kContainFit,
};

// A page number to draw on the canvas.  The text is already formatted.
struct TextCommand {
  std::string text;
  // Top-left of the text box, matching the legacy
  //     (cx - text_width // 2 + x_off, cy - text_height // 2 + y_off)
  // calculation.  The renderer measures with DirectWrite and reports a warning if
  // its metrics differ from the legacy Pillow bounding box.
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::int32_t font_size_px = 0;
  // Kept for diagnostics: which tile this number belongs to.
  std::int32_t slot_index = 0;
};

// One image drawn on the canvas.
struct Placement {
  std::string asset_id;  // empty for a blank slot (nothing is drawn)
  // Index in the canvas entry, i.e. the item order, NOT the visual position.
  std::int32_t logical_index = 0;
  // Visual slot: 0..1 for landscape, 0..3 for portrait, after reading-direction
  // remapping.
  std::int32_t slot = 0;
  // Destination rectangle in canvas pixels.
  PixelRect destination;
  FitMode fit_mode = FitMode::kCoverCrop;
  PageFit page_fit = PageFit::kFill;
  // Source crop in source pixels for kCoverCrop.  For kContainFit the whole source
  // is used and this is the full image.  Kept fractional because Pillow's crop box
  // is fractional (see SourceBox).
  SourceBox source_box;
  // True when the legacy engine used the half-page/quadrant region instead of the
  // tile (the "_" special-image rule).
  bool used_free_region = false;
  bool special = false;
};

// A dashed guide overlay.  Preview only -- never rendered into an export.
struct GuideLine {
  PixelRect rect;        // degenerate rect for a straight line
  bool vertical = true;  // vertical line at x == rect.x, else horizontal at y
};

// Everything needed to render one canvas.
struct CanvasLayout {
  std::int32_t canvas_width = 0;
  std::int32_t canvas_height = 0;
  // The fixed 300-DPI canvas the legacy program used.  Kept alongside the actual
  // render size so a preview can be a scaled-down render of the same geometry.
  std::int32_t reference_width = 0;
  std::int32_t reference_height = 0;

  // Scaled-and-truncated legacy parameters, recorded so the differences report and
  // the UI can show the effective values instead of the raw settings.
  std::int32_t margin_px = 0;
  std::int32_t spacing_px = 0;
  std::int32_t font_size_px = 0;
  std::int32_t offset_x_px = 0;
  std::int32_t offset_y_px = 0;

  std::vector<PixelRect> tiles;   // 2 or 4 destination tiles
  std::vector<Placement> placements;
  std::vector<TextCommand> texts;
  std::vector<GuideLine> guides;

  bool shows_page_numbers = false;
};

// Source image dimensions, supplied by the caller so the core never decodes.
struct AssetSize {
  std::string asset_id;
  std::int32_t width = 0;
  std::int32_t height = 0;
};

// Compute the layout for one canvas.
//
// ``render_width``/``render_height`` allow a downscaled preview: the legacy preview
// worker renders the same geometry at a lower DPI override and the guides are
// derived from the resulting width.  Passing the fixed canvas size (0,0) means
// "full export resolution".
[[nodiscard]] PixelSize imposition_canvas_px(const CollageRecipe& recipe);

[[nodiscard]] Result<CanvasLayout> plan_canvas(const CanvasEntry& entry,
                                               const CollageRecipe& recipe,
                                               const std::vector<AssetSize>& asset_sizes,
                                               std::int32_t render_width = 0,
                                               std::int32_t render_height = 0);


// Which source pixel rectangle ImageOps.fit would crop for a cover-crop fit.
//
// Port of Pillow ImageOps.fit with bleed=0 and centering=(0.5, 0.5): compute the
// crop box that matches the target aspect ratio, then centre it.  Verified against
// Pillow 12.3 by comparing the resulting sampled corners.
[[nodiscard]] Result<SourceBox> cover_crop_box(double source_width,
                                               double source_height,
                                               double target_width,
                                               double target_height);

// Contain-fit geometry: the scaled size and the centred position inside the region.
struct ContainFit {
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::int32_t x = 0;
  std::int32_t y = 0;
};

// Port of the legacy load_special placement.
//
// halign/valign are the values the legacy engine passes: "right"/"left" for the
// horizontal side facing the vertical centre axis, and "center" vertically.
[[nodiscard]] Result<ContainFit> contain_fit(std::int32_t source_width,
                                            std::int32_t source_height,
                                            const PixelRect& region,
                                            const char* halign,
                                            const char* valign);

}  // namespace ccs::core

#endif  // CCS_CORE_LAYOUT_H_

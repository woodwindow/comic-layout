// Paper definitions and the legacy-v1 conversion rules.
//
// Two different DPI behaviours coexist in the legacy program and must not be
// unified:
//
//   * Collage canvases always use the fixed 300-DPI size from PAPER_SIZES, and
//     the selected DPI is only written into the PNG metadata.  Showing "600 DPI"
//     therefore does NOT double the canvas pixel dimensions.
//   * Cover canvases convert millimetres at the selected DPI, so 600 DPI really
//     does produce twice the pixels.
//
// utils.py computes PAPER_SIZES as
//     max(1, int(round(mm * 300 / 25.4)))
// with Python's ties-to-even rounding, which is why this header routes every
// conversion through py_round.
#ifndef CCS_CORE_PAPER_H_
#define CCS_CORE_PAPER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ccs::core {

// Paper size in millimetres, portrait orientation (width <= height).
struct PaperMillimetres {
  double width_mm = 0.0;
  double height_mm = 0.0;
};

// Pixel size in the legacy fixed 300-DPI table, or the DPI-scaled cover size.
struct PixelSize {
  std::int32_t width = 0;
  std::int32_t height = 0;

  friend bool operator==(const PixelSize&, const PixelSize&) = default;
};

// Paper series used by the UI to group the flat paper list.
enum class PaperSeries : std::uint8_t { kA, kB, kC, kChineseTrim };

struct PaperDefinition {
  std::string_view name;      // "A4", "B5", "16开"
  PaperSeries series = PaperSeries::kA;
  PaperMillimetres mm{};
};

// The full paper table from utils.PAPER_SIZES_MM, in declaration order.
[[nodiscard]] const std::vector<PaperDefinition>& paper_definitions();

// Look up a paper by exact name.  Returns nullptr for unknown names; callers
// decide whether that is an error or a fallback to A4.
[[nodiscard]] const PaperDefinition* find_paper(std::string_view name);

// PaperSeries member names, in the order SERIES_MAP declares them.
[[nodiscard]] const std::vector<std::string_view>& paper_series_names();

// Names belonging to one series, matching SERIES_MAP: A0..A10, B0..B10,
// C0..C10 and the Chinese trim sizes.
[[nodiscard]] std::vector<std::string_view> papers_in_series(PaperSeries series);

// utils.mm_to_px: max(1, int(round(mm * dpi / 25.4))).
[[nodiscard]] std::int32_t mm_to_px(double mm, int dpi);

// The fixed 300-DPI collage canvas for a paper, honouring orientation.
// Matches utils.PAPER_SIZES plus the landscape width/height swap.
[[nodiscard]] PixelSize collage_canvas_px(std::string_view paper, bool landscape);

// The DPI-scaled canvas used by the cover engine, always landscape:
//     canvas_w_mm = max(paper_w, paper_h); canvas_h_mm = min(paper_w, paper_h)
[[nodiscard]] PixelSize cover_canvas_px(std::string_view paper, int dpi);

// Book region geometry for the cover engine, in millimetres.
struct CoverBookGeometry {
  double book_long_mm = 0.0;
  double book_short_mm = 0.0;
  double cover_width_mm = 0.0;
  double region_height_mm = 0.0;
  double flap_width_mm = 0.0;
  double spine_width_mm = 0.0;
  double total_width_mm = 0.0;
  double total_height_mm = 0.0;
};

// Compute the cover geometry exactly as cover_engine.render_cover does:
//   landscape book -> height = short, width = long / 2
//   portrait  book -> height = long / 2, width = short / 2
//   flap = cover_width * 0.618 when enabled, otherwise 0
//   total = 2*flap + 2*cover + spine
[[nodiscard]] std::optional<CoverBookGeometry> compute_cover_geometry(std::string_view book_paper,
                                                                     bool book_landscape,
                                                                     bool show_flap,
                                                                     double spine_width_mm);

// Pixel form of the cover geometry at the selected DPI.  Reproduces the exact
// expression order of render_cover, including the `if show_flap else 0` guards
// that keep a disabled flap at exactly zero pixels.
//
// The millimetre fields mirror the legacy ``sizes`` dict, which carried both unit
// systems because the UI readout and the size export print millimetres while the
// composites are built in pixels.
struct CoverPixelGeometry {
  std::int32_t cover_w_px = 0;
  std::int32_t flap_w_px = 0;
  std::int32_t spine_w_px = 0;
  std::int32_t total_w_px = 0;
  std::int32_t total_h_px = 0;
  std::int32_t canvas_w_px = 0;
  std::int32_t canvas_h_px = 0;

  double canvas_w_mm = 0.0;
  double canvas_h_mm = 0.0;
  double cover_w_mm = 0.0;
  double flap_w_mm = 0.0;
  double spine_w_mm = 0.0;
  double total_w_mm = 0.0;
  double total_h_mm = 0.0;
};

[[nodiscard]] std::optional<CoverPixelGeometry> compute_cover_pixels(
    std::string_view canvas_paper, std::string_view book_paper, bool book_landscape, bool show_flap,
    double spine_width_mm, int dpi);

}  // namespace ccs::core

#endif  // CCS_CORE_PAPER_H_

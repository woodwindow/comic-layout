#include "ccs/core/paper.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "ccs/core/py_numeric.h"

namespace ccs::core {
namespace {

// utils.PAPER_SIZES_MM, verbatim and in declaration order.
constexpr PaperDefinition kPapers[] = {
    {"A0", PaperSeries::kA, {841, 1189}},
    {"A1", PaperSeries::kA, {594, 841}},
    {"A2", PaperSeries::kA, {420, 594}},
    {"A3", PaperSeries::kA, {297, 420}},
    {"A4", PaperSeries::kA, {210, 297}},
    {"A5", PaperSeries::kA, {148, 210}},
    {"A6", PaperSeries::kA, {105, 148}},
    {"A7", PaperSeries::kA, {74, 105}},
    {"A8", PaperSeries::kA, {52, 74}},
    {"A9", PaperSeries::kA, {37, 52}},
    {"A10", PaperSeries::kA, {26, 37}},
    {"B0", PaperSeries::kB, {1000, 1414}},
    {"B1", PaperSeries::kB, {707, 1000}},
    {"B2", PaperSeries::kB, {500, 707}},
    {"B3", PaperSeries::kB, {353, 500}},
    {"B4", PaperSeries::kB, {250, 353}},
    {"B5", PaperSeries::kB, {176, 250}},
    {"B6", PaperSeries::kB, {125, 176}},
    {"B7", PaperSeries::kB, {88, 125}},
    {"B8", PaperSeries::kB, {62, 88}},
    {"B9", PaperSeries::kB, {44, 62}},
    {"B10", PaperSeries::kB, {31, 44}},
    {"C0", PaperSeries::kC, {917, 1297}},
    {"C1", PaperSeries::kC, {648, 917}},
    {"C2", PaperSeries::kC, {458, 648}},
    {"C3", PaperSeries::kC, {324, 458}},
    {"C4", PaperSeries::kC, {229, 324}},
    {"C5", PaperSeries::kC, {162, 229}},
    {"C6", PaperSeries::kC, {114, 162}},
    {"C7", PaperSeries::kC, {81, 114}},
    {"C8", PaperSeries::kC, {57, 81}},
    {"C9", PaperSeries::kC, {40, 57}},
    {"C10", PaperSeries::kC, {28, 40}},
    {"全开", PaperSeries::kChineseTrim, {889, 1194}},
    {"对开", PaperSeries::kChineseTrim, {597, 889}},
    {"4开", PaperSeries::kChineseTrim, {444, 597}},
    {"8开", PaperSeries::kChineseTrim, {298, 444}},
    {"16开", PaperSeries::kChineseTrim, {222, 298}},
    {"32开", PaperSeries::kChineseTrim, {148, 222}},
    {"64开", PaperSeries::kChineseTrim, {111, 148}},
};

constexpr double kMmPerInch = 25.4;
constexpr int kLegacyCollageDpi = 300;
constexpr double kFlapRatio = 0.618;

}  // namespace

const std::vector<PaperDefinition>& paper_definitions() {
  static const std::vector<PaperDefinition> papers(std::begin(kPapers), std::end(kPapers));
  return papers;
}

const PaperDefinition* find_paper(std::string_view name) {
  for (const PaperDefinition& paper : paper_definitions()) {
    if (paper.name == name) {
      return &paper;
    }
  }
  return nullptr;
}

const std::vector<std::string_view>& paper_series_names() {
  static const std::vector<std::string_view> names = {"A系列", "B系列", "C系列", "开本规格"};
  return names;
}

std::vector<std::string_view> papers_in_series(PaperSeries series) {
  std::vector<std::string_view> result;
  for (const PaperDefinition& paper : paper_definitions()) {
    if (paper.series == series) {
      result.push_back(paper.name);
    }
  }
  return result;
}

std::int32_t mm_to_px(double mm, int dpi) {
  std::int32_t pixels = 1;
  if (!py_round_i32(mm * static_cast<double>(dpi) / kMmPerInch, pixels)) {
    return 1;
  }
  return std::max<std::int32_t>(1, pixels);
}

PixelSize collage_canvas_px(std::string_view paper_name, bool landscape) {
  const PaperDefinition* paper = find_paper(paper_name);
  if (paper == nullptr) {
    paper = find_paper("A4");
  }
  // utils.PAPER_SIZES: max(1, int(round(mm * 300 / 25.4))).
  const std::int32_t width = mm_to_px(paper->mm.width_mm, kLegacyCollageDpi);
  const std::int32_t height = mm_to_px(paper->mm.height_mm, kLegacyCollageDpi);
  if (landscape) {
    return PixelSize{height, width};
  }
  return PixelSize{width, height};
}

PixelSize cover_canvas_px(std::string_view paper_name, int dpi) {
  const PaperDefinition* paper = find_paper(paper_name);
  if (paper == nullptr) {
    paper = find_paper("A4");
  }
  // render_cover fixes the canvas to landscape by sorting the two edges.
  const double wide_mm = std::max(paper->mm.width_mm, paper->mm.height_mm);
  const double tall_mm = std::min(paper->mm.width_mm, paper->mm.height_mm);
  const int effective_dpi = dpi > 0 ? dpi : kLegacyCollageDpi;
  return PixelSize{mm_to_px(wide_mm, effective_dpi), mm_to_px(tall_mm, effective_dpi)};
}

std::optional<CoverBookGeometry> compute_cover_geometry(std::string_view book_paper,
                                                       bool book_landscape, bool show_flap,
                                                       double spine_width_mm) {
  const PaperDefinition* paper = find_paper(book_paper);
  if (paper == nullptr) {
    paper = find_paper("A4");
  }
  if (!std::isfinite(spine_width_mm)) {
    return std::nullopt;
  }
  // Bound the spine before it enters the geometry.  A finite but enormous value (1e308)
  // passes isfinite, then makes total_width_mm astronomically large, and the renderer's
  // `pixels.resize(byte_size())` tries to allocate exabytes -- the process HANGS instead of
  // returning an error.  Observed as a real denial of service via jobs.start.
  //
  // A real book spine is a few millimetres; 10 metres is far beyond any legitimate use and
  // keeps every downstream product finite.
  constexpr double kMaxSpineWidthMm = 10'000.0;
  if (spine_width_mm < 0.0 || spine_width_mm > kMaxSpineWidthMm) {
    return std::nullopt;
  }

  CoverBookGeometry geometry;
  geometry.book_long_mm = std::max(paper->mm.width_mm, paper->mm.height_mm);
  geometry.book_short_mm = std::min(paper->mm.width_mm, paper->mm.height_mm);

  if (book_landscape) {
    geometry.region_height_mm = geometry.book_short_mm;
    geometry.cover_width_mm = geometry.book_long_mm / 2.0;
  } else {
    geometry.region_height_mm = geometry.book_long_mm / 2.0;
    geometry.cover_width_mm = geometry.book_short_mm / 2.0;
  }

  geometry.flap_width_mm = show_flap ? geometry.cover_width_mm * kFlapRatio : 0.0;
  geometry.spine_width_mm = spine_width_mm;
  geometry.total_width_mm =
      2.0 * geometry.flap_width_mm + 2.0 * geometry.cover_width_mm + spine_width_mm;
  geometry.total_height_mm = geometry.region_height_mm;
  return geometry;
}

std::optional<CoverPixelGeometry> compute_cover_pixels(std::string_view canvas_paper,
                                                       std::string_view book_paper,
                                                       bool book_landscape, bool show_flap,
                                                       double spine_width_mm, int dpi) {
  const int effective_dpi = dpi > 0 ? dpi : kLegacyCollageDpi;
  const auto geometry = compute_cover_geometry(book_paper, book_landscape, show_flap, spine_width_mm);
  if (!geometry.has_value()) {
    return std::nullopt;
  }

  const PixelSize canvas = cover_canvas_px(canvas_paper, effective_dpi);
  CoverPixelGeometry pixels;
  pixels.cover_w_px = mm_to_px(geometry->cover_width_mm, effective_dpi);
  pixels.flap_w_px = show_flap ? mm_to_px(geometry->flap_width_mm, effective_dpi) : 0;
  pixels.spine_w_px = spine_width_mm > 0 ? mm_to_px(geometry->spine_width_mm, effective_dpi) : 0;
  pixels.total_w_px = mm_to_px(geometry->total_width_mm, effective_dpi);
  pixels.total_h_px = mm_to_px(geometry->total_height_mm, effective_dpi);
  pixels.canvas_w_px = canvas.width;
  pixels.canvas_h_px = canvas.height;

  // Millimetre values, carried alongside the pixels exactly like the legacy sizes
  // dict did (the UI readout and the size export print millimetres).
  const PaperDefinition* canvas_paper_def = find_paper(canvas_paper);
  if (canvas_paper_def == nullptr) {
    canvas_paper_def = find_paper("A4");
  }
  pixels.canvas_w_mm = std::max(canvas_paper_def->mm.width_mm, canvas_paper_def->mm.height_mm);
  pixels.canvas_h_mm = std::min(canvas_paper_def->mm.width_mm, canvas_paper_def->mm.height_mm);
  pixels.cover_w_mm = geometry->cover_width_mm;
  pixels.flap_w_mm = geometry->flap_width_mm;
  pixels.spine_w_mm = geometry->spine_width_mm;
  pixels.total_w_mm = geometry->total_width_mm;
  pixels.total_h_mm = geometry->total_height_mm;
  return pixels;
}

}  // namespace ccs::core

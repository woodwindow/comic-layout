// Verify the paper tables and the two distinct DPI conversion rules.
//
// The single most likely compatibility regression in the whole rewrite is
// "helpfully" scaling the collage canvas with the DPI setting.  The legacy
// program does NOT do that: collage pixels are always the fixed 300-DPI table and
// the DPI value only lands in the PNG metadata.  Covers are the opposite and do
// scale.  These tests pin both behaviours.
#include "ccs/core/paper.h"

#include <cmath>
#include <string>
#include <vector>

#include "ccs/core/py_numeric.h"
#include "test.h"

using ccs::core::collage_canvas_px;
using ccs::core::compute_cover_geometry;
using ccs::core::compute_cover_pixels;
using ccs::core::cover_canvas_px;
using ccs::core::find_paper;
using ccs::core::mm_to_px;
using ccs::core::paper_definitions;
using ccs::core::PixelSize;

TEST_CASE("paper table matches utils.PAPER_SIZES_MM") {
  struct Expect {
    const char* name;
    double w;
    double h;
  };
  const std::vector<Expect> expected = {
      {"A0", 841, 1189},  {"A4", 210, 297},   {"A5", 148, 210},   {"A10", 26, 37},
      {"B0", 1000, 1414}, {"B5", 176, 250},   {"C0", 917, 1297},  {"C10", 28, 40},
      {"全开", 889, 1194}, {"对开", 597, 889},  {"16开", 222, 298}, {"64开", 111, 148},
  };
  for (const auto& item : expected) {
    const auto* paper = find_paper(item.name);
    CHECK(paper != nullptr);
    if (paper == nullptr) {
      continue;
    }
    CHECK_NEAR(paper->mm.width_mm, item.w, 1e-9);
    CHECK_NEAR(paper->mm.height_mm, item.h, 1e-9);
  }
}

TEST_CASE("paper table has the same 40 entries as the legacy dict") {
  // 11 A + 11 B + 11 C + 7 Chinese trim sizes
  CHECK_EQ(paper_definitions().size(), std::size_t{40});
}

TEST_CASE("unknown paper is rejected instead of silently substituted") {
  CHECK(find_paper("A4") != nullptr);
  CHECK(find_paper("a4") == nullptr);
  CHECK(find_paper("") == nullptr);
  CHECK(find_paper("Letter") == nullptr);
}

TEST_CASE("collage canvas is the fixed 300-DPI table") {
  // utils.PAPER_SIZES["A4"] == (2480, 3508)
  const PixelSize portrait = collage_canvas_px("A4", false);
  CHECK_EQ(portrait.width, 2480);
  CHECK_EQ(portrait.height, 3508);

  const PixelSize landscape = collage_canvas_px("A4", true);
  CHECK_EQ(landscape.width, 3508);
  CHECK_EQ(landscape.height, 2480);
}

TEST_CASE("collage canvas cannot scale with the DPI setting") {
  // There is deliberately no DPI parameter: a 600 DPI request keeps the same
  // 2480x3508 A4 pixels and only the PNG metadata changes.
  const PixelSize a4 = collage_canvas_px("A4", false);
  CHECK_EQ(a4.width, 2480);
  CHECK_EQ(a4.height, 3508);
}

TEST_CASE("A0 collage canvas is the large sample used by memory budgeting") {
  // 841mm x 1189mm at 300 DPI
  const PixelSize a0 = collage_canvas_px("A0", false);
  CHECK_EQ(a0.width, 9933);
  CHECK_EQ(a0.height, 14043);
  // 9933 * 14043 * 4 bytes ~= 532 MiB, matching the documented A0 buffer figure.
  const std::int64_t bytes = static_cast<std::int64_t>(a0.width) * a0.height * 4;
  const double mib = static_cast<double>(bytes) / (1024.0 * 1024.0);
  CHECK(mib > 530.0 && mib < 535.0);
}

TEST_CASE("A4 RGBA buffer is the documented 33.19 MiB") {
  const PixelSize a4 = collage_canvas_px("A4", true);
  const std::int64_t bytes = static_cast<std::int64_t>(a4.width) * a4.height * 4;
  const double mib = static_cast<double>(bytes) / (1024.0 * 1024.0);
  CHECK(mib > 33.0 && mib < 33.4);
}

TEST_CASE("mm_to_px uses ties-to-even and never returns zero") {
  CHECK_EQ(mm_to_px(25.4, 300), 300);
  CHECK_EQ(mm_to_px(210, 300), 2480);
  CHECK_EQ(mm_to_px(297, 300), 3508);
  // A zero or negative dimension still produces at least one pixel, matching
  // max(1, int(round(...))) in utils.mm_to_px.
  CHECK_EQ(mm_to_px(0.0, 300), 1);
  CHECK_EQ(mm_to_px(0.001, 300), 1);
}

TEST_CASE("cover canvas scales with DPI, unlike the collage canvas") {
  const PixelSize dpi300 = cover_canvas_px("A4", 300);
  const PixelSize dpi600 = cover_canvas_px("A4", 600);
  // A4 is 210x297mm; the cover canvas is always landscape.
  CHECK_EQ(dpi300.width, 3508);
  CHECK_EQ(dpi300.height, 2480);
  CHECK_EQ(dpi600.width, 7016);
  CHECK_EQ(dpi600.height, 4961);
  // Exactly double within one pixel of rounding.
  CHECK(dpi600.width - 2 * dpi300.width <= 1);
  CHECK(dpi600.height - 2 * dpi300.height <= 1);
}

TEST_CASE("cover geometry: landscape book") {
  // A4 book, landscape: cover height = 210mm (short edge), width = 297/2 = 148.5mm
  const auto geometry = compute_cover_geometry("A4", /*book_landscape=*/true, /*show_flap=*/true,
                                               /*spine_width_mm=*/10.0);
  CHECK(geometry.has_value());
  if (!geometry) {
    return;
  }
  CHECK_NEAR(geometry->book_long_mm, 297.0, 1e-9);
  CHECK_NEAR(geometry->book_short_mm, 210.0, 1e-9);
  CHECK_NEAR(geometry->cover_width_mm, 148.5, 1e-9);
  CHECK_NEAR(geometry->region_height_mm, 210.0, 1e-9);
  CHECK_NEAR(geometry->flap_width_mm, 148.5 * 0.618, 1e-9);
  CHECK_NEAR(geometry->total_width_mm, 2 * 148.5 * 0.618 + 2 * 148.5 + 10.0, 1e-9);
  CHECK_NEAR(geometry->total_height_mm, 210.0, 1e-9);
}

TEST_CASE("cover geometry: portrait book") {
  // A4 book, portrait: height = 297/2 = 148.5mm, width = 210/2 = 105mm
  const auto geometry = compute_cover_geometry("A4", /*book_landscape=*/false, /*show_flap=*/true,
                                               /*spine_width_mm=*/10.0);
  CHECK(geometry.has_value());
  if (!geometry) {
    return;
  }
  CHECK_NEAR(geometry->cover_width_mm, 105.0, 1e-9);
  CHECK_NEAR(geometry->region_height_mm, 148.5, 1e-9);
  CHECK_NEAR(geometry->flap_width_mm, 105.0 * 0.618, 1e-9);
}

TEST_CASE("cover geometry: disabled flap is exactly zero") {
  const auto geometry = compute_cover_geometry("A4", true, /*show_flap=*/false, 10.0);
  CHECK(geometry.has_value());
  if (!geometry) {
    return;
  }
  CHECK_NEAR(geometry->flap_width_mm, 0.0, 1e-12);
  CHECK_NEAR(geometry->total_width_mm, 2 * 148.5 + 10.0, 1e-9);
}

TEST_CASE("cover geometry: zero spine width collapses the spine") {
  const auto geometry = compute_cover_geometry("A4", true, true, 0.0);
  CHECK(geometry.has_value());
  if (!geometry) {
    return;
  }
  CHECK_NEAR(geometry->spine_width_mm, 0.0, 1e-12);
  CHECK_NEAR(geometry->total_width_mm, 2 * 148.5 * 0.618 + 2 * 148.5, 1e-9);
}

TEST_CASE("cover pixels keep a disabled flap at zero, not at a rounded sliver") {
  // render_cover computes flap_w_px = mm_to_px(flap_w_mm) if show_flap else 0.
  // Without that guard a 0.0mm flap would still become 1px through max(1, ...).
  const auto with = compute_cover_pixels("A4", "A4", true, /*show_flap=*/true, 10.0, 300);
  const auto without = compute_cover_pixels("A4", "A4", true, /*show_flap=*/false, 10.0, 300);
  CHECK(with.has_value());
  CHECK(without.has_value());
  if (!with || !without) {
    return;
  }
  CHECK(with->flap_w_px > 0);
  CHECK_EQ(without->flap_w_px, 0);
}

TEST_CASE("cover pixels: zero spine width keeps the spine at zero pixels") {
  const auto pixels = compute_cover_pixels("A4", "A4", true, true, /*spine_width_mm=*/0.0, 300);
  CHECK(pixels.has_value());
  if (!pixels) {
    return;
  }
  CHECK_EQ(pixels->spine_w_px, 0);
}

TEST_CASE("cover pixels: total size is not simply the sum of the parts") {
  // Each region is rounded independently, so total_w_px can differ from
  // cover*2 + flap*2 + spine by a pixel or two.  The legacy program used the
  // independently rounded total, so the canvas window must too.
  const auto pixels = compute_cover_pixels("A4", "A4", true, true, 10.0, 300);
  CHECK(pixels.has_value());
  if (!pixels) {
    return;
  }
  const std::int32_t sum = 2 * pixels->cover_w_px + 2 * pixels->flap_w_px + pixels->spine_w_px;
  CHECK(std::abs(pixels->total_w_px - sum) <= 3);
}

TEST_CASE("cover pixels: canvas is narrower than the unfold for A4 at 300 DPI") {
  const auto pixels = compute_cover_pixels("A4", "A4", true, true, 10.0, 300);
  CHECK(pixels.has_value());
  if (!pixels) {
    return;
  }
  // total_w for A4 landscape with flap ~= 2*91.8 + 297 + 10 = 490.6mm -> ~5794px
  // canvas_w is 3508px, so the unfold is wider and gets centred with a negative
  // offset.  This is the normal case, which is why py_floor_div matters.
  CHECK(pixels->total_w_px > pixels->canvas_w_px);
  CHECK(pixels->total_h_px <= pixels->canvas_h_px);
}

TEST_CASE("cover pixels: invalid spine width is rejected") {
  CHECK(!compute_cover_pixels("A4", "A4", true, true, std::nan(""), 300).has_value());
}

TEST_CASE("series grouping matches SERIES_MAP") {
  using ccs::core::PaperSeries;
  using ccs::core::papers_in_series;
  CHECK_EQ(papers_in_series(PaperSeries::kA).size(), std::size_t{11});
  CHECK_EQ(papers_in_series(PaperSeries::kB).size(), std::size_t{11});
  CHECK_EQ(papers_in_series(PaperSeries::kC).size(), std::size_t{11});
  CHECK_EQ(papers_in_series(PaperSeries::kChineseTrim).size(), std::size_t{7});

  // Bind the vector to a named local: the string_views point into its storage, so
  // calling front() on a temporary would leave them dangling.
  const std::vector<std::string_view> a_series = papers_in_series(PaperSeries::kA);
  CHECK_EQ(a_series.front(), std::string_view("A0"));
  CHECK_EQ(a_series.back(), std::string_view("A10"));
}

CCS_TEST_MAIN()

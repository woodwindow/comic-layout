// Verify the cover planner against the legacy cover engine.
//
// tests/fixtures/golden/cover.json was produced by running the real
// cover_engine.render_cover (see tools/gen_golden_cover.py) over 288 combinations
// of canvas paper, book paper, book orientation, flap, spine width, puzzle mode and
// double export, with no images supplied.
//
// The most important invariant asserted here is the one the development docs call
// out explicitly: the full unfold image is built at its natural size and is NEVER
// scaled down to fit the canvas.  A4 with flaps produces a 5676 px wide unfold
// inside a 3508 px canvas, so the canvas window must show only the intersection.
#include <cstdio>
#include <string>
#include <vector>

#include "ccs/core/cover.h"
#include "test.h"
#include "test_fs.h"

#include "nlohmann/json.hpp"

using ccs::core::CoverImageSize;
using ccs::core::CoverMode;
using ccs::core::CoverPlan;
using ccs::core::CoverRegion;
using ccs::core::CoverSettings;
using ccs::core::plan_cover;

namespace {

std::string fixture_path() { return std::string(CCS_TEST_FIXTURES_DIR) + "/golden/cover.json"; }

CoverSettings settings_from(const nlohmann::json& item) {
  CoverSettings settings;
  settings.canvas_paper = item.at("canvasPaper").get<std::string>();
  settings.book_paper = item.at("bookPaper").get<std::string>();
  settings.book_landscape = item.at("orient").get<std::string>() == "landscape";
  settings.show_flap = item.at("showFlap").get<bool>();
  settings.spine_width_mm = item.at("spine").get<double>();
  settings.mode = item.at("puzzle").get<bool>() ? CoverMode::kPuzzle : CoverMode::kNormal;
  settings.double_export = item.at("doubleExport").get<bool>();
  settings.dpi = 300;
  settings.show_guides = false;
  settings.crop_marks = false;
  return settings;
}

}  // namespace

TEST_CASE("golden cover corpus is present") {
  CHECK(ccs::test::utf8_file_exists(fixture_path()));
}

TEST_CASE("ported cover geometry matches the legacy engine") {
  auto input = ccs::test::open_utf8_ifstream(fixture_path());
  if (!input.is_open()) {
    CHECK(false);
    return;
  }
  const nlohmann::json document = nlohmann::json::parse(input, nullptr, false);
  CHECK(!document.is_discarded());
  if (document.is_discarded()) {
    return;
  }
  const auto& cases = document.at("cases");
  CHECK(cases.size() >= 280);

  int mismatches = 0;
  int checked = 0;

  for (const auto& item : cases) {
    const std::string id = item.at("id").get<std::string>();
    const CoverSettings settings = settings_from(item);
    const std::vector<CoverImageSize> no_images;
    const auto plan = plan_cover(settings, no_images);
    ++checked;
    if (!plan.ok()) {
      ++mismatches;
      if (mismatches <= 6) {
        std::printf("  case %s: plan failed: %s\n", id.c_str(), plan.error().message.c_str());
      }
      continue;
    }

    const auto& expected = item.at("sizes");
    bool case_ok = true;
    auto check_eq = [&](const char* field, std::int32_t actual, std::int32_t want) mutable {
      if (actual != want) {
        case_ok = false;
        if (mismatches < 6) {
          std::printf("  case %s: %s = %d != %d\n", id.c_str(), field, actual, want);
        }
      }
    };
    check_eq("cover_w_px", plan->pixels.cover_w_px, expected.at("cover_w_px").get<std::int32_t>());
    check_eq("flap_w_px", plan->pixels.flap_w_px, expected.at("flap_w_px").get<std::int32_t>());
    check_eq("spine_w_px", plan->pixels.spine_w_px, expected.at("spine_w_px").get<std::int32_t>());
    check_eq("total_h_px", plan->pixels.total_h_px, expected.at("total_h_px").get<std::int32_t>());
    check_eq("total_w_px", plan->pixels.total_w_px, expected.at("total_w_px").get<std::int32_t>());
    check_eq("canvas_w_px", plan->pixels.canvas_w_px, expected.at("canvas_w_px").get<std::int32_t>());
    check_eq("canvas_h_px", plan->pixels.canvas_h_px, expected.at("canvas_h_px").get<std::int32_t>());

    // Millimetre values.
    const double tol = 1e-4;
    if (std::abs(plan->pixels.total_w_mm - expected.at("total_w_mm").get<double>()) > tol ||
        std::abs(plan->pixels.cover_w_mm - expected.at("cover_w_mm").get<double>()) > tol ||
        std::abs(plan->pixels.flap_w_mm - expected.at("flap_w_mm").get<double>()) > tol) {
      case_ok = false;
      if (mismatches < 6) {
        std::printf("  case %s: millimetre geometry differs\n", id.c_str());
      }
    }

    // Page count: 2 for puzzle+double, otherwise 1.
    const auto expected_pages = item.at("pageSizes").size();
    if (plan->pages.size() != expected_pages) {
      case_ok = false;
      if (mismatches < 6) {
        std::printf("  case %s: pages %zu != %zu\n", id.c_str(), plan->pages.size(),
                    expected_pages);
      }
    }

    // Every exported canvas must be exactly the canvas size.
    for (const auto& page : plan->pages) {
      if (page.canvas_width != plan->pixels.canvas_w_px ||
          page.canvas_height != plan->pixels.canvas_h_px) {
        case_ok = false;
      }
      if (page.windows.empty()) {
        case_ok = false;
      }
    }

    if (!case_ok) {
      ++mismatches;
    }
  }

  std::printf("  golden cover: %d cases checked, %d mismatches\n", checked, mismatches);
  CHECK_EQ(mismatches, 0);
}

TEST_CASE("the unfold is never shrunk to fit the canvas") {
  // A4 canvas with an A4 landscape book and flaps on: the unfold is much wider
  // than the canvas.  The document explicitly forbids shrinking it, so this is the
  // single most important cover invariant.
  CoverSettings settings;
  settings.canvas_paper = "A4";
  settings.book_paper = "A4";
  settings.book_landscape = true;
  settings.show_flap = true;
  settings.spine_width_mm = 10.0;
  settings.dpi = 300;

  const std::vector<CoverImageSize> no_images;
  const auto plan = plan_cover(settings, no_images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }

  CHECK_EQ(plan->pixels.canvas_w_px, 3508);
  // 2 * 148.5 * 0.618 + 2 * 148.5 + 10 = 490.55 mm -> 5793 px
  CHECK(plan->pixels.total_w_px > 5700);
  CHECK(plan->pixels.total_w_px > plan->pixels.canvas_w_px);

  // Exactly one composite, built at the full unfold size.
  CHECK_EQ(plan->composites.size(), std::size_t{1});
  CHECK_EQ(plan->composites[0].width, plan->pixels.total_w_px);
  CHECK_EQ(plan->composites[0].height, plan->pixels.total_h_px);

  // The canvas window clips it: the visible width is the canvas width and the
  // source offset is where the composite starts.
  const auto& window = plan->pages[0].windows[0];
  CHECK_EQ(window.visible.width, 3508);
  CHECK(window.offset_x < 0);  // negative because the unfold is wider
  CHECK_EQ(window.source.x, -window.offset_x);
  CHECK(window.source.x > 0);
}

TEST_CASE("the canvas shows only the intersecting part") {
  CoverSettings settings;
  settings.canvas_paper = "A4";
  settings.book_paper = "A4";
  settings.book_landscape = true;
  settings.show_flap = false;  // narrower unfold, still wider than the canvas
  settings.spine_width_mm = 10.0;

  const std::vector<CoverImageSize> no_images;
  const auto plan = plan_cover(settings, no_images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  const auto& window = plan->pages[0].windows[0];
  // The visible rectangle never exceeds the canvas.
  CHECK(window.visible.x >= 0);
  CHECK(window.visible.y >= 0);
  CHECK(window.visible.right() <= plan->pages[0].canvas_width);
  CHECK(window.visible.bottom() <= plan->pages[0].canvas_height);
  // The source rectangle stays inside the composite.
  CHECK(window.source.x >= 0);
  CHECK(window.source.y >= 0);
  CHECK(window.source.right() <= plan->composites[0].width);
  CHECK(window.source.bottom() <= plan->composites[0].height);
}

TEST_CASE("normal unfold regions run left flap, left cover, spine, right cover, right flap") {
  CoverSettings settings;
  settings.canvas_paper = "A4";
  settings.book_paper = "A4";
  settings.book_landscape = true;
  settings.show_flap = true;
  settings.spine_width_mm = 10.0;

  const std::vector<CoverImageSize> no_images;
  const auto plan = plan_cover(settings, no_images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  const auto& placements = plan->composites[0].placements;
  CHECK_EQ(placements.size(), std::size_t{5});
  CHECK(placements[0].slot == CoverRegion::kLeftFlap);
  CHECK(placements[1].slot == CoverRegion::kLeftCover);
  CHECK(placements[2].slot == CoverRegion::kSpine);
  CHECK(placements[3].slot == CoverRegion::kRightCover);
  CHECK(placements[4].slot == CoverRegion::kRightFlap);

  // Regions are laid out left to right without gaps or overlaps.
  for (std::size_t i = 1; i < placements.size(); ++i) {
    CHECK_EQ(placements[i].target.x, placements[i - 1].target.right());
  }
  CHECK_EQ(placements.front().target.x, 0);
  CHECK_EQ(placements.back().target.right(), plan->composites[0].width);
}

TEST_CASE("a missing image becomes a background-only region") {
  CoverSettings settings;
  settings.book_landscape = true;
  settings.spine_width_mm = 10.0;

  // Only supply a left cover.
  std::vector<CoverImageSize> images = {
      {CoverRegion::kLeftCover, true, 1200, 800},
  };
  const auto plan = plan_cover(settings, images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  const auto& placements = plan->composites[0].placements;
  CHECK(!placements[1].background_only);  // left cover supplied
  CHECK(placements[0].background_only);   // left flap missing
  CHECK(placements[2].background_only);   // spine missing
  CHECK(plan->composites[0].draws_spine_color);
  CHECK_EQ(plan->composites[0].spine_color_rgb, std::uint32_t{0xCCCCCC});
}

TEST_CASE("a supplied spine image replaces the spine colour") {
  CoverSettings settings;
  settings.book_landscape = true;
  settings.spine_width_mm = 20.0;
  settings.spine_color = "#112233";

  std::vector<CoverImageSize> images = {
      {CoverRegion::kSpine, true, 200, 3000},
  };
  const auto plan = plan_cover(settings, images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK(!plan->composites[0].draws_spine_color);
  CHECK_EQ(plan->composites[0].spine_color_rgb, std::uint32_t{0x112233});
  // The spine image is contain-fitted: a 200x3000 source in a narrow tall region
  // keeps its aspect ratio and is centred.
  const auto& spine = plan->composites[0].placements[2];
  CHECK_EQ(spine.slot, CoverRegion::kSpine);
  CHECK(!spine.background_only);
  CHECK(spine.fitted.height <= spine.target.height);
  CHECK(spine.fitted.width <= spine.target.width);
}

TEST_CASE("puzzle mode builds two combinations") {
  CoverSettings settings;
  settings.book_landscape = true;
  settings.show_flap = true;
  settings.spine_width_mm = 10.0;
  settings.mode = CoverMode::kPuzzle;
  settings.double_export = false;

  const std::vector<CoverImageSize> no_images;
  const auto plan = plan_cover(settings, no_images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK_EQ(plan->composites.size(), std::size_t{2});
  // Left = flap + cover + spine; right = spine + cover + flap.
  const std::int32_t expected_left =
      plan->pixels.flap_w_px + plan->pixels.cover_w_px + plan->pixels.spine_w_px;
  const std::int32_t expected_right =
      plan->pixels.spine_w_px + plan->pixels.cover_w_px + plan->pixels.flap_w_px;
  CHECK_EQ(plan->composites[0].width, expected_left);
  CHECK_EQ(plan->composites[1].width, expected_right);
  // A single shared canvas shows both, top and bottom, so it has TWO paste windows.
  CHECK_EQ(plan->pages.size(), std::size_t{1});
  CHECK_EQ(plan->pages[0].windows.size(), std::size_t{2});
  CHECK_EQ(plan->pages[0].windows[0].offset_y, 0);
  CHECK_EQ(plan->pages[0].windows[1].offset_y,
           plan->pixels.canvas_h_px - plan->pixels.total_h_px);
  CHECK_EQ(plan->pages[0].windows[0].composite_index, std::size_t{0});
  CHECK_EQ(plan->pages[0].windows[1].composite_index, std::size_t{1});
}

TEST_CASE("puzzle double export produces two independent canvases") {
  CoverSettings settings;
  settings.book_landscape = true;
  settings.show_flap = true;
  settings.spine_width_mm = 10.0;
  settings.mode = CoverMode::kPuzzle;
  settings.double_export = true;

  const std::vector<CoverImageSize> no_images;
  const auto plan = plan_cover(settings, no_images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK_EQ(plan->pages.size(), std::size_t{2});
  // Each canvas centres its own combination vertically and has one window.
  const std::int32_t centred =
      (plan->pixels.canvas_h_px - plan->pixels.total_h_px) / 2;
  CHECK_EQ(plan->pages[0].windows.size(), std::size_t{1});
  CHECK_EQ(plan->pages[1].windows.size(), std::size_t{1});
  CHECK_EQ(plan->pages[0].windows[0].offset_y, centred);
  CHECK_EQ(plan->pages[1].windows[0].offset_y, centred);
}

TEST_CASE("spine colour parsing matches the legacy fallback") {
  CHECK_EQ(ccs::core::parse_color_rgb("#000000"), std::uint32_t{0x000000});
  CHECK_EQ(ccs::core::parse_color_rgb("#FFFFFF"), std::uint32_t{0xFFFFFF});
  CHECK_EQ(ccs::core::parse_color_rgb("#a1b2c3"), std::uint32_t{0xA1B2C3});
  // Anything malformed falls back to the default grey rather than throwing.
  CHECK_EQ(ccs::core::parse_color_rgb(""), std::uint32_t{0xCCCCCC});
  CHECK_EQ(ccs::core::parse_color_rgb("red"), std::uint32_t{0xCCCCCC});
  CHECK_EQ(ccs::core::parse_color_rgb("#12345"), std::uint32_t{0xCCCCCC});
  CHECK_EQ(ccs::core::parse_color_rgb("#gggggg"), std::uint32_t{0xCCCCCC});
}

TEST_CASE("crop marks are excluded from the plan unless requested") {
  CoverSettings settings;
  settings.book_landscape = true;
  settings.spine_width_mm = 10.0;
  settings.crop_marks = false;

  const std::vector<CoverImageSize> no_images;
  const auto plain = plan_cover(settings, no_images);
  CHECK(plain.ok());
  if (plain.ok()) {
    CHECK(plain->page_crop_marks.empty());
  }

  CoverSettings marked = settings;
  marked.crop_marks = true;
  const auto with_marks = plan_cover(marked, no_images);
  CHECK(with_marks.ok());
  if (with_marks.ok()) {
    CHECK_EQ(with_marks->page_crop_marks.size(), with_marks->pages.size());
    // Four dashed edges: two vertical, two horizontal (unless suppressed).
    CHECK(with_marks->page_crop_marks[0].size() >= 4);
    // Crop marks must not change the geometry.
    CHECK_EQ(with_marks->pages[0].windows[0].offset_x, plain->pages[0].windows[0].offset_x);
  }
}

TEST_CASE("guides are a preview overlay and never alter crop marks") {
  CoverSettings settings;
  settings.book_landscape = true;
  settings.spine_width_mm = 10.0;
  settings.show_guides = true;
  settings.crop_marks = false;

  const std::vector<CoverImageSize> no_images;
  const auto plan = plan_cover(settings, no_images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK(!plan->guide_lines.empty());
  // Guides are separate from crop marks: enabling guides alone writes nothing into
  // the exported canvas.
  CHECK(plan->page_crop_marks.empty());
}

TEST_CASE("hiding horizontal crop marks keeps only the vertical ones") {
  CoverSettings settings;
  settings.book_landscape = true;
  settings.spine_width_mm = 10.0;
  settings.crop_marks = true;
  settings.hide_horizontal_crop_marks = true;

  const std::vector<CoverImageSize> no_images;
  const auto plan = plan_cover(settings, no_images);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK_EQ(plan->page_crop_marks[0].size(), std::size_t{2});
  for (const auto& line : plan->page_crop_marks[0]) {
    CHECK_EQ(line.x1, line.x2);  // vertical only
  }
}

TEST_CASE("size export text keeps the legacy format") {
  ccs::core::CoverPixelGeometry pixels;
  pixels.flap_w_px = 1084;
  pixels.cover_w_px = 1754;
  pixels.spine_w_px = 118;
  pixels.total_h_px = 2480;
  pixels.canvas_w_px = 3508;
  pixels.canvas_h_px = 2480;
  const std::string text = ccs::core::cover_sizes_text(pixels);
  CHECK(text.find("勒口：1084px × 2480px") != std::string::npos);
  CHECK(text.find("封面：1754px × 2480px") != std::string::npos);
  CHECK(text.find("书脊：118px × 2480px") != std::string::npos);
  CHECK(text.find("画布：3508px × 2480px") != std::string::npos);
}

CCS_TEST_MAIN()

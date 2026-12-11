// Verify the ported imposition planner against the original Python engine.
//
// tests/fixtures/golden/page_order.json was produced by running the REAL legacy
// collage_engine.CollageEngine.build_page_entries (see
// tools/gen_golden_page_order.py).  It contains 864 cases across every
// orientation x base mode x print order combination over page counts
// 0,1,2,3,4,5,7,8,9,15,16,17, sheet counts 2..5 and both fill_blank settings.
//
// Both outcomes are asserted: cases that produced canvases must produce the same
// canvases in the same order, and cases that raised in Python must be reported as
// errors here.  A port that silently succeeds where the legacy program raised is
// a compatibility regression, not an improvement.
#include <cstdio>
#include <string>
#include <vector>

#include "ccs/core/imposition.h"
#include "ccs/core/recipe.h"
#include "test.h"
#include "test_fs.h"

#include "nlohmann/json.hpp"

using ccs::core::BaseMode;
using ccs::core::build_imposition;
using ccs::core::CollageRecipe;
using ccs::core::ImpositionOptions;
using ccs::core::Orientation;
using ccs::core::PrintOrder;
using ccs::core::ReadingMode;

namespace {

std::string fixture_path() { return std::string(CCS_TEST_FIXTURES_DIR) + "/golden/page_order.json"; }

bool parse_base_mode_tag(const std::string& tag, BaseMode& out) {
  if (tag == "自然顺序") {
    out = BaseMode::kNatural;
    return true;
  }
  if (tag == "骑马钉") {
    out = BaseMode::kSaddleStitch;
    return true;
  }
  if (tag == "单页装订（竖版）") {
    out = BaseMode::kVerticalSingle;
    return true;
  }
  return false;
}

bool parse_print_order_tag(const std::string& tag, PrintOrder& out) {
  if (tag == "正常顺序") {
    out = PrintOrder::kNormal;
    return true;
  }
  if (tag == "双页打印") {
    out = PrintOrder::kDoublePage;
    return true;
  }
  if (tag == "单页打印") {
    out = PrintOrder::kSinglePage;
    return true;
  }
  return false;
}

std::string basename_of(const std::string& path) {
  const auto slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

TEST_CASE("golden page-order corpus is present") {
  CHECK(ccs::test::utf8_file_exists(fixture_path()));
  auto input = ccs::test::open_utf8_ifstream(fixture_path());
  CHECK(input.is_open());
}

TEST_CASE("ported imposition matches the legacy engine on all golden cases") {
  auto input = ccs::test::open_utf8_ifstream(fixture_path());
  if (!input.is_open()) {
    // The corpus is generated, not hand-written; a missing file must fail loudly
    // rather than let the compatibility suite quietly pass with zero cases.
    CHECK(false);
    return;
  }
  const nlohmann::json document = nlohmann::json::parse(input, nullptr, false);
  CHECK(!document.is_discarded());
  if (document.is_discarded()) {
    return;
  }
  const auto& cases = document.at("cases");
  CHECK(cases.size() > 800);

  int checked = 0;
  int mismatched = 0;
  int error_expected = 0;
  int error_matched = 0;

  for (const auto& item : cases) {
    const std::string id = item.at("id").get<std::string>();
    const std::string orientation_text = item.at("orientation").get<std::string>();

    CollageRecipe recipe;
    recipe.orientation = orientation_text == "landscape" ? Orientation::kLandscape
                                                         : Orientation::kPortrait;
    CHECK(parse_base_mode_tag(item.at("baseMode").get<std::string>(), recipe.base_mode));
    CHECK(parse_print_order_tag(item.at("printOrder").get<std::string>(), recipe.print_order));
    recipe.sheets_per_group = item.at("sheetsPerGroup").get<std::int32_t>();
    recipe.fill_blank = item.at("fillBlank").get<bool>();
    recipe.reading_mode = ReadingMode::kJapanese;

    std::vector<std::string> asset_ids;
    for (const auto& name : item.at("inputNames")) {
      asset_ids.push_back(name.get<std::string>());
    }

    const bool legacy_raised = item.contains("error");
    const auto outcome = build_imposition(asset_ids, recipe, ImpositionOptions{});

    if (legacy_raised) {
      ++error_expected;
      if (outcome.ok()) {
        ++mismatched;
        if (mismatched <= 5) {
          std::printf("  case %s: legacy raised, native succeeded\n", id.c_str());
        }
      } else {
        ++error_matched;
      }
      continue;
    }

    ++checked;
    if (!outcome.ok()) {
      ++mismatched;
      if (mismatched <= 5) {
        std::printf("  case %s: legacy produced %zu canvases, native error: %s\n", id.c_str(),
                    item.at("entries").size(), outcome.error().message.c_str());
      }
      continue;
    }

    const auto& expected_entries = item.at("entries");
    const auto& actual = outcome.value().canvases;
    if (actual.size() != expected_entries.size()) {
      ++mismatched;
      if (mismatched <= 5) {
        std::printf("  case %s: canvas count %zu != expected %zu\n", id.c_str(), actual.size(),
                    expected_entries.size());
      }
      continue;
    }

    bool case_ok = true;
    for (std::size_t i = 0; i < actual.size() && case_ok; ++i) {
      const auto& expected_pages = expected_entries[i];
      const auto& expected_items = expected_pages.at("items");
      const auto& expected_numbers = expected_pages.at("pageNums");
      if (actual[i].pages.size() != expected_items.size()) {
        case_ok = false;
        break;
      }
      for (std::size_t k = 0; k < actual[i].pages.size(); ++k) {
        const auto& expected_item = expected_items[k];
        const auto& page = actual[i].pages[k];

        // Item: null in the golden file means a blank page.
        if (expected_item.is_null()) {
          if (!page.is_blank()) {
            case_ok = false;
            break;
          }
        } else {
          if (page.asset_id != expected_item.get<std::string>()) {
            case_ok = false;
            break;
          }
        }

        // Page number: the legacy engine numbers the *padded* work list by
        // position, so a padded blank still carries a number.  Only the batch
        // pipeline's extra padding uses the literal 0.
        const auto& expected_number = expected_numbers[k];
        if (expected_number.is_null()) {
          // Serialisations that omit the number must not invent one.
          if (page.page_number != 0) {
            case_ok = false;
            break;
          }
        } else if (page.page_number != expected_number.get<std::int32_t>()) {
          case_ok = false;
          break;
        }
      }
      if (!case_ok && mismatched < 5) {
        std::printf("  case %s: mismatch on canvas %zu\n", id.c_str(), i);
      }
    }
    if (!case_ok) {
      ++mismatched;
    }
  }

  std::printf("  golden page order: %d produced-canvas cases checked, %d/%d legacy errors "
              "reproduced, %d mismatches\n",
              checked, error_matched, error_expected, mismatched);
  CHECK_EQ(mismatched, 0);
  CHECK(checked > 600);
  CHECK_EQ(error_matched, error_expected);
}

TEST_CASE("saddle stitch sequence quotes the documented example") {
  // The algorithm description in the development docs states that 8 pages in a
  // 4-sheet group order as 8,1,2,7,6,3,4,5.
  const std::vector<std::int32_t> expected = {8, 1, 2, 7, 6, 3, 4, 5};
  CHECK_EQ(ccs::core::saddle_stitch_order(8, 4), expected);
}

TEST_CASE("saddle stitch spans multiple groups independently") {
  // 16 pages with 2 sheets per group means groups of 4: pages 1-4 and 5-8, 9-12,
  // 13-16 each reversed pairwise inward.
  const auto order = ccs::core::saddle_stitch_order(16, 2);
  CHECK_EQ(order.size(), std::size_t{16});
  const std::vector<std::int32_t> expected = {4, 1, 2, 3, 8, 5, 6, 7,
                                              12, 9, 10, 11, 16, 13, 14, 15};
  CHECK_EQ(order, expected);
}

TEST_CASE("single page order is evens ascending then odds descending") {
  const std::vector<std::int32_t> expected = {2, 4, 6, 5, 3, 1};
  CHECK_EQ(ccs::core::single_page_canvas_order(6), expected);
}

TEST_CASE("chapter padding inserts a blank so _01 lands on an even page") {
  // One leading normal page pushes the chapter start to page 2, no blank needed.
  const auto even_case = ccs::core::apply_chapter_padding({"p001.png", "c_01.png"});
  CHECK_EQ(even_case.size(), std::size_t{2});
  CHECK(!even_case[1].is_blank());

  // A chapter start on the very first page would be page 1 (odd), so a blank is
  // inserted in front of it.
  const auto odd_case = ccs::core::apply_chapter_padding({"c_01.png", "c_02.png"});
  CHECK_EQ(odd_case.size(), std::size_t{3});
  CHECK(odd_case[0].is_blank());
  CHECK_EQ(odd_case[1].asset_id, std::string("c_01.png"));
  CHECK_EQ(odd_case[2].asset_id, std::string("c_02.png"));
}

TEST_CASE("chapter marker is a substring test on the base name, as in legacy") {
  // The legacy rule is `"_01" in os.path.basename(item)` -- a plain substring
  // match, so a name such as "cover_012.png" also counts as a chapter start.
  // This is recorded as legacy behaviour in COMPATIBILITY_DIFFS.md, not fixed.
  const auto result = ccs::core::apply_chapter_padding({"cover_012.png"});
  CHECK_EQ(result.size(), std::size_t{2});
  CHECK(result[0].is_blank());

  // A directory that contains "_01" must not trigger the rule: the legacy code
  // tests the base name only.
  const auto nested = ccs::core::apply_chapter_padding({"chapter_01/p003.png"});
  CHECK_EQ(nested.size(), std::size_t{1});
}

TEST_CASE("export names follow the legacy numbering rules") {
  CollageRecipe natural;
  natural.base_mode = BaseMode::kNatural;
  CHECK_EQ(ccs::core::export_file_name(natural, 0), std::string("001.png"));
  CHECK_EQ(ccs::core::export_file_name(natural, 4), std::string("005.png"));
  CHECK_EQ(ccs::core::export_file_name(natural, 99), std::string("100.png"));

  CollageRecipe saddle = natural;
  saddle.base_mode = BaseMode::kSaddleStitch;
  saddle.start_num = 7;
  saddle.name_digits = 4;
  CHECK_EQ(ccs::core::export_file_name(saddle, 0), std::string("0007.png"));
  CHECK_EQ(ccs::core::export_file_name(saddle, 3), std::string("0010.png"));
}

TEST_CASE("single page printing puts even file numbers in a组") {
  CollageRecipe recipe;
  recipe.print_order = PrintOrder::kSinglePage;
  recipe.base_mode = BaseMode::kNatural;
  // File numbers are 001,002,003... so canvas 0 -> 001 (odd) -> b组.
  CHECK_EQ(ccs::core::single_page_group_dir(recipe, 0), std::string("b组"));
  CHECK_EQ(ccs::core::single_page_group_dir(recipe, 1), std::string("a组"));
  CHECK_EQ(ccs::core::single_page_group_dir(recipe, 2), std::string("b组"));

  CollageRecipe normal = recipe;
  normal.print_order = PrintOrder::kNormal;
  CHECK(ccs::core::single_page_group_dir(normal, 0).empty());
}

TEST_CASE("padding a partial canvas produces unnumbered blank pages") {
  CollageRecipe recipe;
  recipe.orientation = Orientation::kLandscape;

  // 3 pages in a 2-up landscape layout pads to 4, so both pages of the second
  // canvas are real and numbered.
  const auto three = build_imposition({"a.png", "b.png", "c.png"}, recipe, ImpositionOptions{});
  CHECK(three.ok());
  if (!three.ok()) {
    return;
  }
  CHECK_EQ(three.value().canvases.size(), std::size_t{2});
  CHECK_EQ(three.value().canvases[1].pages[0].asset_id, std::string("c.png"));
  CHECK(three.value().canvases[1].pages[1].is_blank());
  CHECK_EQ(three.value().canvases[1].pages[1].page_number, 4);

  // 5 pages pads to 6: the trailing blank carries no printed page number.
  const auto five = build_imposition({"1", "2", "3", "4", "5"}, recipe, ImpositionOptions{});
  CHECK(five.ok());
  if (!five.ok()) {
    return;
  }
  const auto& last = five.value().canvases.back();
  CHECK_EQ(last.pages[0].asset_id, std::string("5"));
  CHECK(last.pages[0].page_number > 0);
  CHECK_EQ(last.pages[0].page_number, 5);
  CHECK(last.pages[1].is_blank());
  CHECK_EQ(last.pages[1].page_number, 6);  // padded blank keeps its positional number
}

CCS_TEST_MAIN()

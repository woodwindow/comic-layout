// Asset workspace rules: scan policies, sort/rename, selection, splitting.
//
// These tests drive the real services against real directories under work/.  The
// behaviours verified are the ones whose divergence the docs warn about: the selector's
// different extension list and sort order, the square-image rule, odd-width splitting, and
// the `_00` collision case.
#include <string>
#include <vector>

#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/asset_services.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::plan_selection_export;
using ccs::app::plan_sort_export;
using ccs::app::plan_split;
using ccs::app::scan_folder;
using ccs::app::ScanRequest;
using ccs::app::SelectionItem;
using ccs::app::SplitDirection;
using ccs::app::SplitItem;
using ccs::core::ScanPolicy;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/asset_test"; }

struct RootReset {
  RootReset() {
    remove_directory_tree(test_root());
    create_directories(test_root());
  }
};

bool ensure_root() {
  static RootReset reset;
  (void)reset;
  return is_directory(test_root());
}

std::string make_dir(const std::string& name) {
  ensure_root();
  const std::string path = join_path(test_root(), name);
  remove_directory_tree(path);
  create_directories(path);
  return path;
}

// Write a real PNG so dimension probing has something genuine to read.
void write_png(const std::string& dir, const std::string& name, int width, int height) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.assign(image.byte_size(), 200);
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  (void)ccs::ports::write_image_file(join_path(dir, name), image, options);
}

// Adapter for the scan's dimension probe.
ccs::core::Result<std::pair<std::int32_t, std::int32_t>> probe_with_decoder(
    void* context, const std::string& path) {
  auto* decoder = static_cast<ccs::adapters::WicImageDecoder*>(context);
  const auto info = decoder->probe(path);
  if (!info.ok()) {
    return info.error();
  }
  return std::make_pair(info->width, info->height);
}

}  // namespace

TEST_CASE("the general scan sorts naturally and accepts the general extensions") {
  const std::string dir = make_dir("general");
  for (const char* name : {"p10.png", "p2.png", "p1.png"}) {
    write_png(dir, name, 40, 60);
  }
  ScanRequest request;
  request.utf8_folder = dir;
  request.policy = ScanPolicy::kGeneralNatural;
  const auto outcome = scan_folder(request);
  CHECK(outcome.ok());
  if (!outcome.ok()) {
    std::printf("  %s\n", outcome.error().message.c_str());
    return;
  }
  CHECK_EQ(outcome->assets.size(), std::size_t{3});
  CHECK_EQ(outcome->assets[0].display_name, std::string("p1.png"));
  CHECK_EQ(outcome->assets[1].display_name, std::string("p2.png"));
  CHECK_EQ(outcome->assets[2].display_name, std::string("p10.png"));
}

TEST_CASE("the image selector sorts by bytes, so 10 comes before 9") {
  const std::string dir = make_dir("selector");
  for (const char* name : {"9.png", "10.png", "2.png"}) {
    write_png(dir, name, 40, 60);
  }
  ScanRequest request;
  request.utf8_folder = dir;
  request.policy = ScanPolicy::kImageSelector;
  const auto outcome = scan_folder(request);
  CHECK(outcome.ok());
  if (!outcome.ok()) {
    return;
  }
  // Deliberately NOT natural order: this is the documented legacy divergence.
  CHECK_EQ(outcome->assets[0].display_name, std::string("10.png"));
  CHECK_EQ(outcome->assets[1].display_name, std::string("2.png"));
  CHECK_EQ(outcome->assets[2].display_name, std::string("9.png"));
}

TEST_CASE("non-image files are ignored by both policies") {
  const std::string dir = make_dir("filter");
  write_png(dir, "a.png", 40, 60);
  const std::vector<std::uint8_t> junk = {'n', 'o', 't', 'a', 'n', 'i', 'm', 'g'};
  ccs::adapters::win32::write_file_atomic(join_path(dir, "notes.txt"), junk);

  for (const ScanPolicy policy : {ScanPolicy::kGeneralNatural, ScanPolicy::kImageSelector}) {
    ScanRequest request;
    request.utf8_folder = dir;
    request.policy = policy;
    const auto outcome = scan_folder(request);
    CHECK(outcome.ok());
    if (outcome.ok()) {
      CHECK_EQ(outcome->assets.size(), std::size_t{1});
    }
  }
}

TEST_CASE("an empty folder is an explicit error, not an empty success") {
  const std::string dir = make_dir("empty");
  ScanRequest request;
  request.utf8_folder = dir;
  const auto outcome = scan_folder(request);
  CHECK(!outcome.ok());
  if (!outcome.ok()) {
    CHECK(outcome.error().code == ccs::core::ErrorCode::kAssetMissing);
  }
}

TEST_CASE("a missing folder is reported as missing") {
  ScanRequest request;
  request.utf8_folder = join_path(test_root(), "does-not-exist");
  const auto outcome = scan_folder(request);
  CHECK(!outcome.ok());
  if (!outcome.ok()) {
    CHECK(outcome.error().code == ccs::core::ErrorCode::kAssetMissing);
  }
}

TEST_CASE("scanning with dimension probing fills width, height and landscape") {
  const std::string dir = make_dir("probe");
  write_png(dir, "wide.png", 200, 100);
  write_png(dir, "tall.png", 100, 200);
  write_png(dir, "square.png", 150, 150);

  ccs::adapters::WicImageDecoder decoder;
  ScanRequest request;
  request.utf8_folder = dir;
  request.policy = ScanPolicy::kGeneralNatural;
  request.probe_dimensions = true;
  request.probe = &probe_with_decoder;
  request.probe_context = &decoder;

  const auto outcome = scan_folder(request);
  CHECK(outcome.ok());
  if (!outcome.ok()) {
    std::printf("  %s\n", outcome.error().message.c_str());
    return;
  }
  CHECK_EQ(outcome->assets.size(), std::size_t{3});
  for (const auto& asset : outcome->assets) {
    if (asset.display_name == "wide.png") {
      CHECK_EQ(asset.width, 200);
      CHECK_EQ(asset.height, 100);
      CHECK(asset.is_landscape);
    } else if (asset.display_name == "tall.png") {
      CHECK(!asset.is_landscape);
    } else {
      // A square image is NOT landscape: the legacy rule is width > height strictly.
      CHECK_EQ(asset.width, 150);
      CHECK(!asset.is_landscape);
    }
  }
}

TEST_CASE("sort export numbers from the start value and keeps extensions") {
  const auto plan = plan_sort_export({"a.png", "b.jpg", "c.webp"}, 3, 1);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK_EQ(plan->output_names.size(), std::size_t{3});
  CHECK_EQ(plan->output_names[0], std::string("001.png"));
  CHECK_EQ(plan->output_names[1], std::string("002.jpg"));
  CHECK_EQ(plan->output_names[2], std::string("003.webp"));
  CHECK(plan->conflicts.empty());
}

TEST_CASE("sort export honours a non-default start number and digit count") {
  const auto plan = plan_sort_export({"x.png", "y.png"}, 4, 7);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK_EQ(plan->output_names[0], std::string("0007.png"));
  CHECK_EQ(plan->output_names[1], std::string("0008.png"));
}

TEST_CASE("sort export reports an empty source list instead of producing nothing") {
  const auto plan = plan_sort_export({}, 3, 1);
  CHECK(!plan.ok());
}

TEST_CASE("selected images get _00 and everything else keeps its name") {
  std::vector<SelectionItem> items = {
      {"C:/w/a.png", "a.png", false, true},
      {"C:/w/b.png", "b.png", false, false},
      {"C:/w/c.png", "c.png", true, false},  // landscape: cannot be selected
  };
  const auto plan = plan_selection_export(items);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  // Every image is copied; only the selection is suffixed.
  CHECK_EQ(plan->copies.size(), std::size_t{3});
  CHECK_EQ(plan->copies[0].second, std::string("a_00.png"));
  CHECK_EQ(plan->copies[1].second, std::string("b.png"));
  // The landscape item keeps its name even though it was marked selected.
  CHECK_EQ(plan->copies[2].second, std::string("c.png"));
  CHECK_EQ(plan->selected_count, std::int32_t{1});
  CHECK_EQ(plan->landscape_count, std::int32_t{1});
}

TEST_CASE("a selected image whose _00 name already exists is reported as a conflict") {
  // The documented case: an existing "a_00.png" beside a selected "a.png".
  std::vector<SelectionItem> items = {
      {"C:/w/a.png", "a.png", false, true},
      {"C:/w/a_00.png", "a_00.png", false, false},
  };
  const auto plan = plan_selection_export(items);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  // Both would be written as a_00.png; the collision must be visible, not silent.
  CHECK_EQ(plan->conflicts.size(), std::size_t{1});
  CHECK_EQ(plan->conflicts[0], std::string("a_00.png"));
}

TEST_CASE("selection output naming preserves the extension case as given") {
  CHECK_EQ(ccs::app::selection_output_name("page01.png", true), std::string("page01_00.png"));
  CHECK_EQ(ccs::app::selection_output_name("page01.png", false), std::string("page01.png"));
  CHECK_EQ(ccs::app::selection_output_name("noext", true), std::string("noext_00"));
}

TEST_CASE("splitting uses the left/right halves per direction") {
  // Landscape (width > height), so this one really does split.
  const std::vector<SplitItem> items = {{"C:/w/p.png", 1200, 800}};

  const auto japanese = plan_split(items, SplitDirection::kJapanese);
  CHECK(japanese.ok());
  if (japanese.ok()) {
    CHECK_EQ(japanese->size(), std::size_t{1});
    CHECK((*japanese)[0].split);
    CHECK_EQ((*japanese)[0].mid_x, 600);
    CHECK_EQ((*japanese)[0].left_output_name, std::string("p_01.png"));
    CHECK_EQ((*japanese)[0].right_output_name, std::string("p_02.png"));
  }

  const auto chinese = plan_split(items, SplitDirection::kChinese);
  CHECK(chinese.ok());
  if (chinese.ok()) {
    // 国漫: the RIGHT half becomes _01.
    CHECK_EQ((*chinese)[0].right_output_name, std::string("p_01.png"));
    CHECK_EQ((*chinese)[0].left_output_name, std::string("p_02.png"));
  }
}

TEST_CASE("an odd width gives the right half one extra pixel") {
  const auto plan = plan_split({{"C:/w/odd.png", 1601, 900}}, SplitDirection::kJapanese);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  // mid = 1601 // 2 = 800, so left is 800 wide and right is 801.
  CHECK_EQ((*plan)[0].mid_x, 800);
  const std::int32_t left_width = (*plan)[0].mid_x;
  const std::int32_t right_width = 1601 - (*plan)[0].mid_x;
  CHECK_EQ(left_width, 800);
  CHECK_EQ(right_width, 801);
}

TEST_CASE("a square image is copied whole, not split") {
  // The legacy rule is strictly width > height; a square is not landscape.
  const auto plan = plan_split({{"C:/w/sq.png", 500, 500}}, SplitDirection::kJapanese);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK(!(*plan)[0].split);
  CHECK_EQ((*plan)[0].copy_output_name, std::string("sq.png"));
}

TEST_CASE("a portrait image is copied whole") {
  const auto plan = plan_split({{"C:/w/tall.png", 600, 900}}, SplitDirection::kChinese);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK(!(*plan)[0].split);
  CHECK_EQ((*plan)[0].copy_output_name, std::string("tall.png"));
}

TEST_CASE("splitting rejects invalid dimensions rather than computing nonsense") {
  const auto zero = plan_split({{"C:/w/z.png", 0, 0}}, SplitDirection::kJapanese);
  CHECK(!zero.ok());
  // A one-pixel-wide image cannot be split meaningfully.
  const auto thin = plan_split({{"C:/w/t.png", 1, 0}}, SplitDirection::kJapanese);
  CHECK(!thin.ok());
  const auto empty = plan_split({}, SplitDirection::kJapanese);
  CHECK(!empty.ok());
}

TEST_CASE("a mixed batch splits landscapes and copies the rest") {
  const std::vector<SplitItem> items = {
      {"C:/w/a.png", 1000, 400},  // landscape -> split
      {"C:/w/b.png", 400, 1000},  // portrait -> copy
      {"C:/w/c.png", 600, 600},   // square -> copy
  };
  const auto plan = plan_split(items, SplitDirection::kJapanese);
  CHECK(plan.ok());
  if (!plan.ok()) {
    return;
  }
  CHECK_EQ(plan->size(), std::size_t{3});
  CHECK((*plan)[0].split);
  CHECK(!(*plan)[1].split);
  CHECK(!(*plan)[2].split);
}

CCS_TEST_MAIN()

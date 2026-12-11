// Cover export and final tidy.
//
// The cover path reuses the CoverPlanner that already matches 288 golden cases, so these
// tests focus on the compositing: the unfold is never shrunk, the canvas window copies only
// the intersection, and the size report matches the legacy text.
//
// The tidy path is where the docs are most emphatic: nothing the user did not ask for may be
// permanently destroyed, so unkept items are MOVED to a quarantine directory, never deleted.
#include <algorithm>
#include <string>
#include <vector>

#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/cover_and_organize.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::list_directory_entries;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::execute_organize;
using ccs::app::export_cover;
using ccs::app::CoverExportRequest;
using ccs::app::CoverInputImage;
using ccs::app::CoverOutput;
using ccs::app::OrganizeAction;
using ccs::app::OrganizeItem;
using ccs::app::OrganizeOperation;
using ccs::app::OrganizeRequest;
using ccs::app::OrganizeState;
using ccs::app::plan_organize;
using ccs::app::CancelToken;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/cover_org_test"; }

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

void write_image(const std::string& path, int width, int height, std::uint8_t shade) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.resize(image.byte_size(), shade);
  for (std::size_t i = 3; i < image.pixels.size(); i += 4) {
    image.pixels[i] = 255;
  }
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  options.dpi = 300;
  (void)ccs::ports::write_image_file(path, image, options);
}

std::vector<std::string> files_in(const std::string& dir) {
  std::vector<std::string> result;
  const auto entries = list_directory_entries(dir);
  if (!entries.ok()) {
    return result;
  }
  for (const std::string& name : *entries) {
    if (is_file(join_path(dir, name))) {
      result.push_back(name);
    }
  }
  std::sort(result.begin(), result.end());
  return result;
}

}  // namespace

TEST_CASE("cover canvas export writes a windowed canvas at the cover DPI") {
  const std::string src = make_dir("cover_src");
  const std::string cover = join_path(src, "cover.png");
  write_image(cover, 900, 1200, 180);

  const std::string out = join_path(test_root(), "cover_out");
  remove_directory_tree(out);

  CoverExportRequest request;
  request.utf8_output_dir = out;
  request.output = CoverOutput::kCanvas;
  request.settings.canvas_paper = "A4";
  request.settings.book_paper = "A4";
  request.settings.book_landscape = true;
  request.settings.show_flap = true;
  request.settings.spine_width_mm = 10.0;
  request.settings.dpi = 300;
  request.base_name = "封面";
  request.images = {
      {ccs::core::CoverRegion::kLeftCover, cover},
      {ccs::core::CoverRegion::kRightCover, cover},
  };

  CancelToken cancel;
  const auto summary = export_cover(request, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  CHECK_EQ(summary->summary.pages_written, 1);
  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{1});
  CHECK_EQ(produced[0], std::string("封面.png"));

  // The canvas must be exactly the A4 cover canvas (3508 x 2480 at 300 DPI).
  ccs::adapters::WicImageDecoder decoder;
  const auto canvas = decoder.probe(join_path(out, "封面.png"));
  CHECK(canvas.ok());
  if (canvas.ok()) {
    CHECK_EQ(canvas->width, 3508);
    CHECK_EQ(canvas->height, 2480);
  }
}

TEST_CASE("cover unfold export is NOT shrunk to the canvas size") {
  // The documented invariant: the full unfold is written at its natural size even though it
  // is far wider than the canvas.
  const std::string src = make_dir("unfold_src");
  const std::string cover = join_path(src, "c.png");
  write_image(cover, 600, 800, 90);

  const std::string out = join_path(test_root(), "unfold_out");
  remove_directory_tree(out);

  CoverExportRequest request;
  request.utf8_output_dir = out;
  request.output = CoverOutput::kUnfold;
  request.settings.canvas_paper = "A4";
  request.settings.book_paper = "A4";
  request.settings.book_landscape = true;
  request.settings.show_flap = true;
  request.settings.spine_width_mm = 10.0;
  request.settings.dpi = 300;
  request.base_name = "封面";
  request.images = {{ccs::core::CoverRegion::kLeftCover, cover}};

  CancelToken cancel;
  const auto summary = export_cover(request, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{1});

  ccs::adapters::WicImageDecoder decoder;
  const auto unfold = decoder.probe(join_path(out, produced[0]));
  CHECK(unfold.ok());
  if (unfold.ok()) {
    // The unfold for A4 with flaps is ~490mm wide = ~5793 px, much wider than the 3508 px
    // canvas.  It must NOT be clipped down to the canvas.
    CHECK(unfold->width > 3508);
    CHECK(unfold->height <= 2480);
  }
}

TEST_CASE("cover size export writes the legacy text report") {
  const std::string out = join_path(test_root(), "sizes_out");
  remove_directory_tree(out);

  CoverExportRequest request;
  request.utf8_output_dir = out;
  request.output = CoverOutput::kSizes;
  request.settings.canvas_paper = "A4";
  request.settings.book_paper = "A4";
  request.settings.book_landscape = true;
  request.settings.show_flap = true;
  request.settings.spine_width_mm = 10.0;
  request.base_name = "封面尺寸";

  CancelToken cancel;
  const auto summary = export_cover(request, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  // The legacy format is preserved verbatim.
  CHECK(summary->sizes_text.find("勒口：") != std::string::npos);
  CHECK(summary->sizes_text.find("封面：") != std::string::npos);
  CHECK(summary->sizes_text.find("书脊：") != std::string::npos);
  CHECK(summary->sizes_text.find("画布：") != std::string::npos);

  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{1});
  CHECK_EQ(produced[0], std::string("封面尺寸.txt"));
}

TEST_CASE("a cover with no images still produces a valid canvas from the spine colour") {
  const std::string out = join_path(test_root(), "empty_cover_out");
  remove_directory_tree(out);

  CoverExportRequest request;
  request.utf8_output_dir = out;
  request.output = CoverOutput::kCanvas;
  request.settings.spine_width_mm = 20.0;
  request.settings.spine_color = "#ff0000";
  request.base_name = "空封面";

  CancelToken cancel;
  const auto summary = export_cover(request, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{1});
  // And the file is a real readable image.
  ccs::adapters::WicImageDecoder decoder;
  const auto canvas = decoder.probe(join_path(out, produced[0]));
  CHECK(canvas.ok());
}

TEST_CASE("tidy planning reports what would happen without touching anything") {
  ensure_root();
  const std::string root = make_dir("tidy_plan");
  const std::string keep_a = join_path(root, "拼贴temp");
  const std::string drop_b = join_path(root, "分割temp");
  create_directories(keep_a);
  create_directories(drop_b);
  const std::string target = join_path(test_root(), "tidy_target");
  const std::string quarantine = join_path(test_root(), "tidy_quarantine");

  OrganizeRequest request;
  request.utf8_target_dir = target;
  request.utf8_quarantine_dir = quarantine;
  request.items = {{keep_a, OrganizeAction::kKeep}, {drop_b, OrganizeAction::kIsolate}};

  const auto planned = plan_organize(request);
  CHECK(planned.ok());
  if (!planned.ok()) {
    return;
  }
  CHECK_EQ(planned->kept, 1);
  CHECK_EQ(planned->isolated, 1);
  CHECK_EQ(planned->operations.size(), std::size_t{2});

  // Planning must not have moved anything.
  CHECK(is_directory(keep_a));
  CHECK(is_directory(drop_b));
  CHECK(!is_directory(target));
}

TEST_CASE("tidy execution moves kept items and quarantines the rest, never deletes") {
  ensure_root();
  const std::string root = make_dir("tidy_exec");
  const std::string keep_a = join_path(root, "保留temp");
  const std::string drop_b = join_path(root, "丢弃temp");
  create_directories(keep_a);
  create_directories(drop_b);
  // Put real files inside so a move is verifiable.
  write_image(join_path(keep_a, "a.png"), 40, 60, 100);
  write_image(join_path(drop_b, "b.png"), 40, 60, 200);

  const std::string target = join_path(test_root(), "tidy_target2");
  const std::string quarantine = join_path(test_root(), "tidy_quarantine2");
  remove_directory_tree(target);
  remove_directory_tree(quarantine);

  OrganizeRequest request;
  request.utf8_target_dir = target;
  request.utf8_quarantine_dir = quarantine;
  request.items = {{keep_a, OrganizeAction::kKeep}, {drop_b, OrganizeAction::kIsolate}};

  CancelToken cancel;
  const auto summary = execute_organize(request, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  CHECK_EQ(summary->kept, 1);
  CHECK_EQ(summary->isolated, 1);

  // The kept item is in the target.
  CHECK(is_directory(join_path(target, "保留temp")));
  CHECK(is_file(join_path(join_path(target, "保留temp"), "a.png")));
  // The unkept item is in QUARANTINE, not deleted: this is the rule the docs require.
  CHECK(is_directory(join_path(quarantine, "丢弃temp")));
  CHECK(is_file(join_path(join_path(quarantine, "丢弃temp"), "b.png")));
  // The originals are gone (moved), which is correct for a move.
  CHECK(!is_directory(keep_a));
  CHECK(!is_directory(drop_b));
}

TEST_CASE("tidy refuses to delete when no quarantine directory is set") {
  ensure_root();
  const std::string root = make_dir("tidy_noq");
  const std::string drop = join_path(root, "x temp");
  create_directories(drop);

  OrganizeRequest request;
  request.utf8_target_dir = join_path(test_root(), "tidy_t3");
  request.utf8_quarantine_dir = "";  // deliberately missing
  request.items = {{drop, OrganizeAction::kIsolate}};

  const auto planned = plan_organize(request);
  // With nowhere to put the item, the operation must be refused rather than deleted.
  CHECK(!planned.ok());
  if (!planned.ok()) {
    CHECK(planned.error().code == ccs::core::ErrorCode::kInvalidArgument);
  }
  CHECK(is_directory(drop));
}

TEST_CASE("tidy reports a missing candidate instead of failing the whole run") {
  ensure_root();
  const std::string root = make_dir("tidy_missing");
  const std::string real = join_path(root, "real temp");
  create_directories(real);

  OrganizeRequest request;
  request.utf8_target_dir = join_path(test_root(), "tidy_t4");
  request.utf8_quarantine_dir = join_path(test_root(), "tidy_q4");
  request.items = {
      {join_path(root, "never-existed"), OrganizeAction::kKeep},
      {real, OrganizeAction::kKeep},
  };

  const auto planned = plan_organize(request);
  CHECK(planned.ok());
  if (!planned.ok()) {
    return;
  }
  // The missing one is skipped and reported (kept in the list as evidence, not dropped);
  // the real one is still planned.
  CHECK_EQ(planned->operations.size(), std::size_t{2});
  CHECK(!planned->warnings.empty());
  std::size_t skipped = 0;
  std::size_t plannable = 0;
  for (const OrganizeOperation& operation : planned->operations) {
    if (operation.state == OrganizeState::kSkipped) {
      ++skipped;
    } else {
      ++plannable;
    }
  }  CHECK_EQ(skipped, std::size_t{1});
  CHECK_EQ(plannable, std::size_t{1});
}

TEST_CASE("tidy refuses a target nested inside a candidate") {
  ensure_root();
  const std::string root = make_dir("tidy_nest");
  const std::string candidate = join_path(root, "outer temp");
  const std::string nested_target = join_path(candidate, "inside");
  create_directories(candidate);
  create_directories(nested_target);

  OrganizeRequest request;
  request.utf8_target_dir = nested_target;
  request.utf8_quarantine_dir = join_path(test_root(), "tidy_q5");
  request.items = {{candidate, OrganizeAction::kKeep}};

  const auto planned = plan_organize(request);
  // Moving a directory into itself would be nonsense; it must be refused or skipped.
  if (planned.ok()) {
    for (const OrganizeOperation& operation : planned->operations) {
      CHECK(operation.state == OrganizeState::kSkipped);
    }
    CHECK(!planned->warnings.empty());
  } else {
    CHECK(true);
  }
}

CCS_TEST_MAIN()

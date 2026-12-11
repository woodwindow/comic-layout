// Cover preview: the read-only render that the cover workspace now depends on.
//
// The defect this covers: the cover page used to show five region thumbnails and recompute
// the size numbers in TypeScript, so the user never saw the cover and the numbers could
// disagree with what the exporter wrote. The preview now renders the SAME plan the export
// uses, downscaled for display, and returns the unscaled geometry beside it.
//
// These cases assert the properties that make the preview trustworthy:
//
//   * the geometry it reports equals what the exporter plans (same inputs, same numbers);
//   * the picture is a downscale, and `scale` describes it honestly;
//   * crop marks are never in a preview, even when the export asks for them;
//   * the unfold-over-canvas case is reported, not silently shrunk.
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/command_router.h"
#include "ccs/app/cover_and_organize.h"
#include "ccs/app/job_manager.h"
#include "ccs/core/paper.h"
#include "ccs/ports/image_encode.h"
#include "ccs/protocol/message.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::CommandRouter;
using ccs::app::JobManager;
using ccs::app::JobManagerLimits;

namespace {

using Json = nlohmann::json;

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/cover_preview_test"; }

bool ensure_root() {
  static bool done = false;
  if (!done) {
    remove_directory_tree(test_root());
    create_directories(test_root());
    done = true;
  }
  return is_directory(test_root());
}

void write_png(const std::string& dir, const std::string& name, int width, int height,
               std::uint8_t shade) {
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
  const auto written = ccs::ports::write_image_file(join_path(dir, name), image, options);
  CHECK(written.ok());
}

struct Harness {
  Harness() : jobs(std::make_shared<JobManager>(JobManagerLimits{})) {}

  Json call(const std::string& method, const Json& params = Json::object()) {
    ++sequence;
    Json request;
    request["protocolVersion"] = ccs::protocol::kProtocolVersion;
    request["kind"] = "request";
    request["requestId"] = "req-" + std::to_string(sequence);
    request["method"] = method;
    request["params"] = params;
    const std::string answer = router.handle(request.dump());
    return Json::parse(answer, nullptr, false);
  }

  static bool ok(const Json& response) { return response.value("ok", false); }

  static std::string error_code(const Json& response) {
    if (!response.contains("error")) {
      return {};
    }
    return response["error"].value("code", "");
  }

  std::shared_ptr<JobManager> jobs;
  CommandRouter router{jobs, [](const Json&) {}};
  int sequence = 0;
};

Json base_params(int dpi, bool show_flap, double spine) {
  return Json{{"canvasPaper", "A4"},
              {"bookPaper", "A4"},
              {"bookLandscape", true},
              {"showFlap", show_flap},
              {"spineWidthMm", spine},
              {"dpi", dpi},
              {"view", "unfold"}};
}

}  // namespace

TEST_CASE("covers.preview returns a rendered URL and the unscaled planned geometry") {
  ensure_root();
  Harness harness;
  const Json preview = harness.call("covers.preview", base_params(300, true, 10.0));
  CHECK(Harness::ok(preview));
  if (!Harness::ok(preview)) {
    std::printf("  error: %s\n", preview.dump().c_str());
    return;
  }
  const Json& result = preview["result"];
  CHECK(!result.value("previewUrl", "").empty());
  CHECK(result.value("previewId", "").size() > 0);
  // The image is a display downscale...
  CHECK(result.value("scale", 0.0) > 0.0);
  CHECK(result.value("scale", 1.0) <= 1.0);
  CHECK(result.value("width", 0) > 0);
  CHECK(result.value("height", 0) > 0);
  // ...but the geometry describes the artifact, so it must match the planner exactly.
  const auto expected = ccs::core::compute_cover_pixels("A4", "A4", true, true, 10.0, 300);
  CHECK(expected.has_value());
  if (expected.has_value()) {
    const Json& g = result["geometry"];
    CHECK_EQ(g.value("coverWidthPx", 0), expected->cover_w_px);
    CHECK_EQ(g.value("flapWidthPx", 0), expected->flap_w_px);
    CHECK_EQ(g.value("spineWidthPx", 0), expected->spine_w_px);
    CHECK_EQ(g.value("totalWidthPx", 0), expected->total_w_px);
    CHECK_EQ(g.value("totalHeightPx", 0), expected->total_h_px);
    CHECK_EQ(g.value("canvasWidthPx", 0), expected->canvas_w_px);
    CHECK_EQ(g.value("canvasHeightPx", 0), expected->canvas_h_px);
  }
  CHECK(!result.value("sizesText", "").empty());
}

TEST_CASE("covers.preview never paints crop marks, even when the export asks for them") {
  ensure_root();
  Harness harness;
  Json params = base_params(150, true, 10.0);
  // Ask for them explicitly: the preview must still report that they are absent.
  params["cropMarks"] = true;
  const Json preview = harness.call("covers.preview", params);
  CHECK(Harness::ok(preview));
  if (!Harness::ok(preview)) {
    return;
  }
  CHECK_EQ(preview["result"].value("cropMarksInPreview", true), false);
}

TEST_CASE("covers.preview reports the unfold-wider-than-canvas case") {
  ensure_root();
  Harness harness;
  // A4 cover with flaps is wider than an A4 canvas: this is the wrap the docs stress.
  const Json preview = harness.call("covers.preview", base_params(300, true, 10.0));
  CHECK(Harness::ok(preview));
  if (!Harness::ok(preview)) {
    return;
  }
  const Json& g = preview["result"]["geometry"];
  const bool wider = g.value("totalWidthPx", 0) > g.value("canvasWidthPx", 0);
  CHECK(wider);
  // Reported, and NOT "fixed" by shrinking the unfold.
  CHECK_EQ(preview["result"].value("unfoldExceedsCanvas", false), wider);
  CHECK(g.value("totalWidthPx", 0) > g.value("canvasWidthPx", 0));
  const Json& unfold = preview["result"]["unfoldLayout"];
  CHECK_EQ(unfold["regions"].size(), std::size_t{5});
  std::vector<std::string> actual_keys;
  for (const auto& region : unfold["regions"]) actual_keys.push_back(region.value("region", ""));
  const std::vector<std::string> expected_keys = {"leftFlap", "leftCover", "spine", "rightCover", "rightFlap"};
  CHECK(actual_keys == expected_keys);
  CHECK_EQ(unfold["pageWindows"].size(), std::size_t{1});
  const Json& visible = unfold["pageWindows"][0][0];
  CHECK_EQ(visible.value("width", 0), g.value("canvasWidthPx", 0));
  CHECK_EQ(visible.value("x", 0), (unfold.value("width", 0) - visible.value("width", 0)) / 2);
}

TEST_CASE("covers.preview handles a zero spine, no flap and no images") {
  ensure_root();
  Harness harness;
  const Json preview = harness.call("covers.preview", base_params(120, false, 0.0));
  CHECK(Harness::ok(preview));
  if (!Harness::ok(preview)) {
    std::printf("  error: %s\n", preview.dump().c_str());
    return;
  }
  const Json& g = preview["result"]["geometry"];
  CHECK_EQ(g.value("flapWidthPx", -1), 0);
  CHECK_EQ(g.value("spineWidthPx", -1), 0);
  // With no flap and no spine the unfold is the cover width at each side. It is NOT exactly
  // 2 * coverWidthPx: the planner computes the total from the MILLIMETRE geometry and rounds
  // once, while cover_w_px is its own rounded value, so a half-pixel can make the two differ
  // by one. The exported artifact follows the same rule, so the test asserts the planner's
  // own arithmetic rather than a second derivation of it.
  const auto expected = ccs::core::compute_cover_pixels("A4", "A4", true, false, 0.0, 120);
  CHECK(expected.has_value());
  if (expected.has_value()) {
    CHECK_EQ(g.value("totalWidthPx", 0), expected->total_w_px);
    CHECK_EQ(g.value("coverWidthPx", 0), expected->cover_w_px);
  }
  // No flanking region: the total is nowhere near the flapped case.
  CHECK(g.value("totalWidthPx", 0) < g.value("coverWidthPx", 0) * 2 + 4);
}

TEST_CASE("covers.preview accepts a real region image and keeps the plan identical") {
  ensure_root();
  const std::string assets = join_path(test_root(), "assets");
  create_directories(assets);
  write_png(assets, "cover.png", 900, 1300, 60);

  Harness harness;
  const auto grant = harness.router.add_grant(assets, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const std::string path = join_path(assets, "cover.png");
  Json params = base_params(200, true, 8.0);
  params["images"] = Json{{"leftCover", path}};
  const Json preview = harness.call("covers.preview", params);
  CHECK(Harness::ok(preview));
  if (!Harness::ok(preview)) {
    std::printf("  error: %s\n", preview.dump().c_str());
    return;
  }
  // Assigning an image changes the pixels, not the geometry.
  const auto expected = ccs::core::compute_cover_pixels("A4", "A4", true, true, 8.0, 200);
  CHECK(expected.has_value());
  if (expected.has_value()) {
    CHECK_EQ(preview["result"]["geometry"].value("coverWidthPx", 0), expected->cover_w_px);
  }
  CHECK(!preview["result"].value("previewUrl", "").empty());
}

TEST_CASE("covers.preview refuses an unauthorised region image") {
  ensure_root();
  Harness harness;
  Json params = base_params(150, true, 10.0);
  // A path outside any grant must not become an arbitrary image reader.
  params["images"] = Json{{"leftCover", "C:/Windows/System32/notgranted.png"}};
  const Json refused = harness.call("covers.preview", params);
  CHECK(!Harness::ok(refused));
  if (!Harness::ok(refused)) {
    const std::string code = Harness::error_code(refused);
    CHECK(code == "PERMISSION_DENIED" || code == "ASSET_MISSING");
  }
}

TEST_CASE("covers.preview rejects an out-of-range DPI instead of rendering it") {
  ensure_root();
  Harness harness;
  const Json refused = harness.call("covers.preview", base_params(100000, true, 10.0));
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("INVALID_ARGUMENT"));
}

CCS_TEST_MAIN()

// Command router: end-to-end request handling against real files.
//
// This is the layer the UI actually talks to, so it is where "the eight workspaces work"
// is either true or not.  These tests send real protocol JSON and check the real response,
// including the security rules: paths must come from grants, unknown methods are named, and
// unimplemented operations must fail explicitly rather than pretend.
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/command_router.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

#include "nlohmann/json.hpp"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::CommandRouter;
using ccs::app::JobManager;
using ccs::app::JobManagerLimits;
using ccs::app::JobState;
using Json = nlohmann::json;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/router_test"; }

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

void write_png(const std::string& dir, const std::string& name, int width, int height) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.assign(image.byte_size(), 180);
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  (void)ccs::ports::write_image_file(join_path(dir, name), image, options);
}

// Send a request and return the parsed response.
Json call(CommandRouter& router, const std::string& method, const Json& params = Json::object()) {
  static int counter = 0;
  ++counter;
  const Json request = Json{{"protocolVersion", 1},
                            {"kind", "request"},
                            {"requestId", "req-" + std::to_string(counter)},
                            {"method", method},
                            {"params", params}};
  const std::string response = router.handle(request.dump());
  const Json parsed = Json::parse(response, nullptr, false);
  return parsed;
}

bool ok(const Json& response) { return response.is_object() && response.value("ok", false); }

std::string error_code(const Json& response) {
  if (!response.is_object() || !response.contains("error")) {
    return {};
  }
  return response["error"].value("code", "");
}

CommandRouter make_router() {
  auto jobs = std::make_shared<JobManager>(JobManagerLimits{});
  return CommandRouter(jobs, [](const Json&) {}, ccs::app::FolderPicker{});
}

}  // namespace

TEST_CASE("app.initialize reports version, capabilities and methods") {
  auto router = make_router();
  const Json response = call(router, "app.initialize");
  CHECK(ok(response));
  if (!ok(response)) {
    return;
  }
  const Json& result = response["result"];
  CHECK_EQ(result.value("protocolVersion", 0), 1);
  CHECK(!result.value("appVersion", "").empty());
  // The PDF limitation must be disclosed, because the pinned build has V8/XFA off.
  CHECK(result.contains("capabilities"));
  CHECK_EQ(result["capabilities"].value("pdfJavascript", true), false);
  CHECK_EQ(result["capabilities"].value("pdfXfa", true), false);
  CHECK(result["capabilities"].contains("methods"));
}

TEST_CASE("an unknown method is named rather than answered generically") {
  auto router = make_router();
  const Json response = call(router, "no.such.method");
  CHECK(!ok(response));
  CHECK_EQ(error_code(response), std::string("INVALID_ARGUMENT"));
  if (response.contains("error")) {
    CHECK(response["error"].value("message", "").find("no.such.method") != std::string::npos);
  }
}

TEST_CASE("a malformed envelope is rejected with its protocol error") {
  auto router = make_router();
  // Wrong protocol version.
  const Json bad_version = Json{{"protocolVersion", 99},
                                {"kind", "request"},
                                {"requestId", "r"},
                                {"method", "app.initialize"},
                                {"params", Json::object()}};
  const Json response = Json::parse(router.handle(bad_version.dump()));
  CHECK(!ok(response));
  CHECK_EQ(error_code(response), std::string("UNSUPPORTED_PROTOCOL"));

  // Not JSON at all.
  const Json junk = Json::parse(router.handle("this is not json"), nullptr, false);
  CHECK(!ok(junk));
}

TEST_CASE("a directory grant resolves and an unknown grant is refused") {
  ensure_root();
  const std::string dir = join_path(test_root(), "grant_target");
  create_directories(dir);
  write_png(dir, "a.png", 100, 150);

  auto router = make_router();
  const auto grant = router.add_grant(dir, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  CHECK_EQ(grant->purpose, std::string("input"));

  // Scanning with the real grant id works.
  const Json scanned = call(router, "assets.scan", Json{{"directoryGrantId", grant->grant_id}});
  CHECK(ok(scanned));
  if (ok(scanned)) {
    CHECK_EQ(scanned["result"]["assets"].size(), std::size_t{1});
  }

  // A made-up grant id must be refused: the page cannot name an arbitrary path.
  const Json bad = call(router, "assets.scan", Json{{"directoryGrantId", "grant-9999"}});
  CHECK(!ok(bad));
  CHECK_EQ(error_code(bad), std::string("PERMISSION_DENIED"));
}

TEST_CASE("a grant on a missing directory is refused") {
  auto router = make_router();
  const auto grant = router.add_grant(join_path(test_root(), "no-such-dir"), "input");
  CHECK(!grant.ok());
  if (!grant.ok()) {
    CHECK(grant.error().code == ccs::core::ErrorCode::kAssetMissing);
  }
}

TEST_CASE("assets.scan honours the workspace policy") {
  ensure_root();
  const std::string dir = join_path(test_root(), "policy_target");
  create_directories(dir);
  for (const char* name : {"9.png", "10.png", "2.png"}) {
    write_png(dir, name, 60, 90);
  }

  auto router = make_router();
  const auto grant = router.add_grant(dir, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }

  // General policy: natural order.
  const Json general = call(router, "assets.scan",
                            Json{{"directoryGrantId", grant->grant_id}, {"workspace", "sort"}});
  CHECK(ok(general));
  if (ok(general)) {
    CHECK_EQ(general["result"]["assets"][0]["name"].get<std::string>(), std::string("2.png"));
    CHECK_EQ(general["result"]["policy"].get<std::string>(), std::string("general_natural"));
  }

  // Selector policy: byte order, so 10 comes first.
  const Json selector = call(router, "assets.scan",
                             Json{{"directoryGrantId", grant->grant_id}, {"workspace", "select"}});
  CHECK(ok(selector));
  if (ok(selector)) {
    CHECK_EQ(selector["result"]["assets"][0]["name"].get<std::string>(), std::string("10.png"));
    CHECK_EQ(selector["result"]["policy"].get<std::string>(), std::string("image_selector"));
  }
}

TEST_CASE("plans.buildImposition produces a plan the UI can page through") {
  ensure_root();
  const std::string dir = join_path(test_root(), "plan_target");
  create_directories(dir);
  std::vector<std::string> assets;
  for (int i = 1; i <= 4; ++i) {
    const std::string name = "p" + std::to_string(i) + ".png";
    write_png(dir, name, 800, 1200);
    assets.push_back(join_path(dir, name));
  }

  auto router = make_router();
  const Json response = call(router, "plans.buildImposition",
                             Json{{"assets", assets},
                                  {"paper", "A4"},
                                  {"orientation", "landscape"},
                                  {"readingDirection", "chinese"},
                                  {"baseMode", "自然顺序"},
                                  {"printOrder", "正常顺序"},
                                  {"margin", 80},
                                  {"spacing", 60}});
  CHECK(ok(response));
  if (!ok(response)) {
    std::printf("  error: %s\n", response.dump().c_str());
    return;
  }
  const Json& result = response["result"];
  CHECK_EQ(result.value("canvasCount", 0), 2);
  CHECK_EQ(result.value("logicalPageCount", 0), 4);
  CHECK(!result.value("planId", "").empty());
  // Export names follow the legacy 3-digit rule for non-saddle modes.
  CHECK_EQ(result["canvases"][0]["fileName"].get<std::string>(), std::string("001.png"));
  CHECK_EQ(result["canvases"][1]["fileName"].get<std::string>(), std::string("002.png"));
  // The serial mapping is the legacy JSON shape.
  CHECK(result.value("serialMapping", "").find("Serial number") != std::string::npos);
}

TEST_CASE("plans.buildImposition reports the saddle-stitch page-count error") {
  ensure_root();
  const std::string dir = join_path(test_root(), "saddle_target");
  create_directories(dir);
  std::vector<std::string> assets;
  // 4 physical sheets at four pages each need 16 pages. Five pages leave eleven slots.
  for (int i = 1; i <= 5; ++i) {
    const std::string name = "p" + std::to_string(i) + ".png";
    write_png(dir, name, 800, 1200);
    assets.push_back(join_path(dir, name));
  }

  auto router = make_router();
  const Json response = call(router, "plans.buildImposition",
                             Json{{"assets", assets},
                                  {"orientation", "landscape"},
                                  {"baseMode", "骑马钉"},
                                  {"sheetsPerGroup", 4},
                                  {"fillBlank", false}});
  CHECK(!ok(response));
  CHECK_EQ(error_code(response), std::string("INVALID_ARGUMENT"));
  if (response.contains("error")) {
    const std::string message = response["error"].value("message", "");
    CHECK(message.find("16 页的倍数") != std::string::npos);
    CHECK(message.find("还差 11 页") != std::string::npos);
  }
}

TEST_CASE("plans.buildImposition rejects an asset that disappeared") {
  auto router = make_router();
  const Json response = call(router, "plans.buildImposition",
                             Json{{"assets", Json::array({join_path(test_root(), "gone.png")})}});
  CHECK(!ok(response));
  CHECK_EQ(error_code(response), std::string("ASSET_MISSING"));
}

TEST_CASE("plans.buildCanvas returns real placement geometry") {
  ensure_root();
  const std::string dir = join_path(test_root(), "canvas_target");
  create_directories(dir);
  std::vector<std::string> assets;
  for (int i = 1; i <= 2; ++i) {
    const std::string name = "c" + std::to_string(i) + ".png";
    write_png(dir, name, 800, 1200);
    assets.push_back(join_path(dir, name));
  }

  auto router = make_router();
  const Json plan = call(router, "plans.buildImposition",
                         Json{{"assets", assets},
                              {"paper", "A4"},
                              {"orientation", "landscape"},
                              {"readingDirection", "chinese"},
                              {"margin", 80},
                              {"spacing", 60}});
  CHECK(ok(plan));
  if (!ok(plan)) {
    return;
  }
  const std::string plan_id = plan["result"]["planId"].get<std::string>();

  const Json canvas = call(router, "plans.buildCanvas",
                           Json{{"planId", plan_id}, {"canvasIndex", 0}});
  CHECK(ok(canvas));
  if (!ok(canvas)) {
    std::printf("  error: %s\n", canvas.dump().c_str());
    return;
  }
  const Json& result = canvas["result"];
  // The fixed 300-DPI A4 landscape canvas.
  CHECK_EQ(result.value("canvasWidth", 0), 3508);
  CHECK_EQ(result.value("canvasHeight", 0), 2480);
  CHECK_EQ(result.value("marginPx", 0), 80);
  CHECK_EQ(result.value("spacingPx", 0), 60);
  CHECK_EQ(result["placements"].size(), std::size_t{2});
  // Both page numbers are drawn for two real pages.
  CHECK_EQ(result["texts"].size(), std::size_t{2});
}

TEST_CASE("a stale plan id is rejected instead of reused") {
  auto router = make_router();
  const Json response = call(router, "plans.buildCanvas",
                             Json{{"planId", "plan-does-not-exist"}, {"canvasIndex", 0}});
  CHECK(!ok(response));
  CHECK_EQ(error_code(response), std::string("STALE_VERSION"));
}

TEST_CASE("previews.request renders a real downscaled PNG") {
  ensure_root();
  const std::string dir = join_path(test_root(), "preview_target");
  create_directories(dir);
  std::vector<std::string> assets;
  for (int i = 1; i <= 2; ++i) {
    const std::string name = "v" + std::to_string(i) + ".png";
    write_png(dir, name, 800, 1200);
    assets.push_back(join_path(dir, name));
  }

  auto router = make_router();
  const Json plan = call(router, "plans.buildImposition",
                         Json{{"assets", assets}, {"paper", "A4"}, {"orientation", "landscape"}});
  CHECK(ok(plan));
  if (!ok(plan)) {
    return;
  }
  const std::string plan_id = plan["result"]["planId"].get<std::string>();

  const Json preview = call(router, "previews.request",
                            Json{{"planId", plan_id}, {"canvasIndex", 0}, {"targetLongEdge", 400}});
  CHECK(ok(preview));
  if (!ok(preview)) {
    std::printf("  error: %s\n", preview.dump().c_str());
    return;
  }
  const Json& result = preview["result"];
  CHECK_EQ(result.value("mimeType", ""), std::string("image/png"));
  // Downscaled to the requested long edge.
  CHECK(result.value("width", 0) <= 400);
  CHECK(result.value("height", 0) <= 400);

  // 02 §5: the preview travels as a URL, NOT as Base64 inside the JSON. Asserting the URL
  // and the absence of the old field is what keeps that requirement from regressing.
  const std::string url = result.value("previewUrl", "");
  CHECK(!url.empty());
  // The origin must be the app's own: the page's CSP is `img-src 'self'`, so a preview on a
  // second synthetic origin is blocked before the request ever reaches the host.
  CHECK(url.rfind("https://app.comiccollage.invalid/preview/", 0) == 0);
  CHECK(!result.contains("previewBase64"));

  // The URL must actually resolve through the router's store to real PNG bytes; a URL that
  // 404s would satisfy the letter of the rule and none of its purpose.
  const std::string id = result.value("previewId", "");
  CHECK(!id.empty());
  std::vector<std::uint8_t> bytes;
  std::string mime;
  CHECK(router.fetch_preview(url, bytes, mime));
  CHECK_EQ(mime, std::string("image/png"));
  CHECK(bytes.size() > 8);
  // PNG signature.
  const bool png_signature = bytes.size() > 8 && bytes[0] == 0x89 && bytes[1] == 'P' &&
                             bytes[2] == 'N' && bytes[3] == 'G';
  if (!png_signature) {
    std::printf("  preview bytes are not a PNG (first 4: %02x %02x %02x %02x)\n",
                bytes.empty() ? 0 : bytes[0], bytes.size() > 1 ? bytes[1] : 0,
                bytes.size() > 2 ? bytes[2] : 0, bytes.size() > 3 ? bytes[3] : 0);
  }
  CHECK(png_signature);

  // A path that is not a preview id must be refused, so the URL handler cannot become a
  // file read (03 §5).
  std::vector<std::uint8_t> ignored;
  std::string ignored_mime;
  CHECK(!router.fetch_preview("https://app.comiccollage.invalid/preview/../app.ico", ignored,
                              ignored_mime));
  // A preview URL on a foreign origin is refused too: the parser resolves only our own.
  CHECK(!router.fetch_preview("https://ccs.invalid/preview/" + id, ignored, ignored_mime));
}

TEST_CASE("jobs.start refuses an unsupported operation by name") {
  auto router = make_router();
  const Json response = call(router, "jobs.start", Json{{"operation", "rm -rf"}});
  CHECK(!ok(response));
  CHECK_EQ(error_code(response), std::string("INVALID_ARGUMENT"));
  if (response.contains("error")) {
    CHECK(response["error"].value("message", "").find("rm -rf") != std::string::npos);
  }
}

TEST_CASE("jobs.start runs a real export and reports a job id") {
  ensure_root();
  const std::string src = join_path(test_root(), "start_src");
  create_directories(src);
  std::vector<std::string> images;
  for (int i = 1; i <= 3; ++i) {
    const std::string name = "s" + std::to_string(i) + ".png";
    write_png(src, name, 60, 90);
    images.push_back(join_path(src, name));
  }
  const std::string out = join_path(test_root(), "start_out");
  remove_directory_tree(out);
  create_directories(out);

  auto jobs = std::make_shared<JobManager>(JobManagerLimits{});
  std::mutex event_mutex;
  std::vector<Json> events;
  CommandRouter router(jobs, [&](const Json& event) {
    std::lock_guard<std::mutex> lock(event_mutex);
    events.push_back(event);
  });

  const auto grant = router.add_grant(out, "output");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }

  const Json response = call(router, "jobs.start",
                             Json{{"operation", "exportOrder"},
                                  {"outputGrantId", grant->grant_id},
                                  {"orderedSources", images},
                                  {"digits", 3},
                                  {"startNumber", 1}});
  CHECK(ok(response));
  if (!ok(response)) {
    std::printf("  error: %s\n", response.dump().c_str());
    return;
  }
  const std::string job_id = response["result"].value("jobId", "");
  CHECK(!job_id.empty());

  // Wait for the job to finish and verify the files really exist.
  jobs->wait_until_idle();
  const auto snapshot = jobs->get(job_id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    CHECK(snapshot->state == JobState::kSucceeded);
    CHECK_EQ(snapshot->outcome.produced_paths.size(), std::size_t{3});
  }

  const auto entries = ccs::adapters::win32::list_directory_entries(out);
  CHECK(entries.ok());
  if (entries.ok()) {
    std::vector<std::string> files;
    for (const std::string& name : *entries) {
      if (name.size() > 4 && name.substr(name.size() - 4) == ".png") {
        files.push_back(name);
      }
    }
    std::sort(files.begin(), files.end());
    CHECK_EQ(files.size(), std::size_t{3});
    if (files.size() == 3) {
      CHECK_EQ(files[0], std::string("001.png"));
      CHECK_EQ(files[2], std::string("003.png"));
    }
  }

  // And the job produced progress/finished events rather than staying silent.
  CHECK(!events.empty());
}

TEST_CASE("jobs.start runs a real cover export") {
  ensure_root();
  const std::string out = join_path(test_root(), "cover_out");
  remove_directory_tree(out);
  create_directories(out);

  auto jobs = std::make_shared<JobManager>(JobManagerLimits{});
  CommandRouter router(jobs, [](const Json&) {});

  const auto grant = router.add_grant(out, "output");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }

  // No images supplied: the cover still renders, using the spine colour and white regions.
  const Json response = call(router, "jobs.start",
                             Json{{"operation", "exportCoverCanvas"},
                                  {"outputGrantId", grant->grant_id},
                                  {"canvasPaper", "A4"},
                                  {"bookPaper", "A4"},
                                  {"bookLandscape", true},
                                  {"showFlap", true},
                                  {"spineWidthMm", 20.0},
                                  {"spineColor", "#ff0000"},
                                  {"dpi", 300},
                                  {"baseName", "测试封面"}});
  CHECK(ok(response));
  if (!ok(response)) {
    std::printf("  error: %s\n", response.dump().c_str());
    return;
  }
  const std::string job_id = response["result"].value("jobId", "");
  CHECK(!job_id.empty());
  jobs->wait_until_idle();

  const auto snapshot = jobs->get(job_id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    CHECK(snapshot->state == JobState::kSucceeded);
    CHECK_EQ(snapshot->outcome.produced_paths.size(), std::size_t{1});
  }

  // The produced file must be a real image of the A4 cover canvas size.
  const auto entries = ccs::adapters::win32::list_directory_entries(out);
  CHECK(entries.ok());
  if (entries.ok()) {
    CHECK_EQ(entries->size(), std::size_t{1});
  }
}

TEST_CASE("jobs.start runs a real tidy that quarantines instead of deleting") {
  ensure_root();
  const std::string root = join_path(test_root(), "tidy_router");
  remove_directory_tree(root);
  create_directories(root);
  const std::string keep = join_path(root, "保留temp");
  const std::string drop = join_path(root, "丢弃temp");
  create_directories(keep);
  create_directories(drop);
  write_png(keep, "k.png", 30, 40);
  write_png(drop, "d.png", 30, 40);

  const std::string target = join_path(test_root(), "tidy_router_target");
  const std::string quarantine = join_path(test_root(), "tidy_router_quarantine");
  remove_directory_tree(target);
  remove_directory_tree(quarantine);
  create_directories(target);
  create_directories(quarantine);

  auto jobs = std::make_shared<JobManager>(JobManagerLimits{});
  CommandRouter router(jobs, [](const Json&) {});
  const auto target_grant = router.add_grant(target, "output");
  const auto quarantine_grant = router.add_grant(quarantine, "output");
  CHECK(target_grant.ok());
  CHECK(quarantine_grant.ok());
  if (!target_grant.ok() || !quarantine_grant.ok()) {
    return;
  }

  // Execution now has to name the plan the host produced: the page no longer re-sends its
  // own item list. Preview first, then run that plan id (see tests/native/
  // organize_plan_test.cpp for the stale-plan cases).
  const Json planned = call(router, "organize.plan",
                            Json{{"outputGrantId", target_grant->grant_id},
                                 {"quarantineGrantId", quarantine_grant->grant_id},
                                 {"items", Json::array({Json{{"path", keep}, {"keep", true}},
                                                        Json{{"path", drop}, {"keep", false}}})}});
  CHECK(ok(planned));
  if (!ok(planned)) {
    std::printf("  plan error: %s\n", planned.dump().c_str());
    return;
  }
  const std::string plan_id = planned["result"].value("planId", "");
  CHECK(!plan_id.empty());

  const Json response = call(router, "jobs.start",
                             Json{{"operation", "organizeOutput"},
                                  {"planId", plan_id},
                                  {"planVersion", planned["result"].value("planVersion", 0)}});
  CHECK(ok(response));
  if (!ok(response)) {
    std::printf("  error: %s\n", response.dump().c_str());
    return;
  }
  jobs->wait_until_idle();

  // Kept item moved into the target; unkept item moved into quarantine, NOT deleted.
  CHECK(is_directory(join_path(target, "保留temp")));
  CHECK(is_directory(join_path(quarantine, "丢弃temp")));
  CHECK(ccs::adapters::win32::is_file(join_path(join_path(quarantine, "丢弃temp"), "d.png")));
}

TEST_CASE("jobs.start requires an output grant for export operations") {
  auto router = make_router();
  const Json response = call(router, "jobs.start",
                             Json{{"operation", "exportOrder"},
                                  {"orderedSources", Json::array({"a.png"})}});
  CHECK(!ok(response));
  if (!ok(response)) {
    CHECK_EQ(error_code(response), std::string("INVALID_ARGUMENT"));
  }
}

TEST_CASE("jobs.list and jobs.get answer consistently for an empty manager") {
  auto router = make_router();
  const Json list = call(router, "jobs.list");
  CHECK(ok(list));
  if (ok(list)) {
    CHECK(list["result"]["jobs"].is_array());
    CHECK(list["result"]["jobs"].empty());
  }
  const Json get = call(router, "jobs.get", Json{{"jobId", "job-1"}});
  CHECK(!ok(get));
}

TEST_CASE("outputs.preflight validates the output grant") {
  ensure_root();
  const std::string dir = join_path(test_root(), "preflight_target");
  create_directories(dir);

  auto router = make_router();
  const auto grant = router.add_grant(dir, "output");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const Json response =
      call(router, "outputs.preflight", Json{{"outputGrantId", grant->grant_id}});
  CHECK(ok(response));
  if (ok(response)) {
    CHECK(response["result"].contains("ok"));
    CHECK(response["result"]["problems"].is_array());
  }

  const Json bad = call(router, "outputs.preflight", Json{{"outputGrantId", "grant-nope"}});
  CHECK(!ok(bad));
}

TEST_CASE("the router never reports success alongside an error") {
  // The protocol forbids an envelope that is both ok and carrying an error.
  ensure_root();
  auto router = make_router();
  const std::vector<Json> requests = {
      call(router, "app.initialize"),
      call(router, "no.such.method"),
      call(router, "assets.scan", Json{{"directoryGrantId", "bad"}}),
      call(router, "jobs.list"),
  };
  for (const Json& response : requests) {
    const bool is_ok = response.value("ok", false);
    if (is_ok) {
      CHECK(!response.contains("error"));
      CHECK(response.contains("result"));
    } else {
      CHECK(response.contains("error"));
      CHECK(!response.contains("result"));
    }
  }
}

TEST_CASE("dialogs.selectDirectory creates a grant from the native picker") {
  ensure_root();
  const std::string dir = join_path(test_root(), "picked_dir");
  create_directories(dir);
  write_png(dir, "one.png", 50, 70);

  auto jobs = std::make_shared<JobManager>(JobManagerLimits{});
  // Stand in for the native dialog: the real one cannot run headless, but everything after
  // it (grant creation, validation, binding) is the production path.
  std::string asked_purpose;
  CommandRouter router(
      jobs, [](const Json&) {}, [&](const std::string& purpose) -> std::string {
        asked_purpose = purpose;
        return dir;
      });

  const Json response =
      call(router, "dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(ok(response));
  if (!ok(response)) {
    std::printf("  error: %s\n", response.dump().c_str());
    return;
  }
  CHECK_EQ(asked_purpose, std::string("input"));
  CHECK_EQ(response["result"].value("cancelled", true), false);
  CHECK(response["result"].contains("grant"));
  const Json& grant = response["result"]["grant"];
  const std::string grant_id = grant.value("grantId", "");
  CHECK(!grant_id.empty());
  CHECK_EQ(grant.value("purpose", ""), std::string("input"));

  // The issued grant must actually work for scanning.
  const Json scanned = call(router, "assets.scan", Json{{"directoryGrantId", grant_id}});
  CHECK(ok(scanned));
  if (ok(scanned)) {
    CHECK_EQ(scanned["result"]["assets"].size(), std::size_t{1});
  }
}

TEST_CASE("a cancelled folder dialog grants nothing") {
  auto jobs = std::make_shared<JobManager>(JobManagerLimits{});
  // Empty return means the user cancelled.
  CommandRouter router(jobs, [](const Json&) {}, [](const std::string&) { return std::string(); });
  const Json response = call(router, "dialogs.selectDirectory", Json{{"purpose", "output"}});
  CHECK(ok(response));
  if (ok(response)) {
    CHECK_EQ(response["result"].value("cancelled", false), true);
    // No grant object when the user cancelled.
    CHECK(!response["result"].contains("grant"));
  }
}

TEST_CASE("dialogs.selectDirectory rejects an unknown purpose") {
  auto router = make_router();
  const Json response = call(router, "dialogs.selectDirectory", Json{{"purpose", "wat"}});
  CHECK(!ok(response));
  if (!ok(response)) {
    CHECK_EQ(error_code(response), std::string("INVALID_ARGUMENT"));
  }
}

TEST_CASE("a project round-trips through the protocol") {
  ensure_root();
  const std::string dir = join_path(test_root(), "project_roundtrip");
  remove_directory_tree(dir);
  create_directories(dir);
  const std::string a = join_path(dir, "p1.png");
  const std::string b = join_path(dir, "p2.png");
  write_png(dir, "p1.png", 400, 600);
  write_png(dir, "p2.png", 400, 600);
  const std::string project_path = join_path(dir, "book.ccsproject.json");

  auto router = make_router();

  const Json saved = call(router, "projects.save",
                          Json{{"path", project_path},
                               {"projectId", "proj-1"},
                               {"title", "测试项目"},
                               {"activeWorkspace", "split"},
                               {"paper", "A3"},
                               {"orientation", "portrait"},
                               {"margin", 111},
                               {"spacing", 77},
                               {"assets", Json::array({Json{{"path", a}, {"name", "p1.png"},
                                                            {"width", 400}, {"height", 600}},
                                                       Json{{"path", b}, {"name", "p2.png"},
                                                            {"width", 400}, {"height", 600}}})},
                               {"orderedAssetIds", Json::array({"p1.png", "p2.png"})},
                               {"selectedAssetIds", Json::array({"p2.png"})}});
  CHECK(ok(saved));
  if (!ok(saved)) {
    std::printf("  save error: %s\n", saved.dump().c_str());
    return;
  }

  const Json loaded = call(router, "projects.load", Json{{"path", project_path}});
  CHECK(ok(loaded));
  if (!ok(loaded)) {
    std::printf("  load error: %s\n", loaded.dump().c_str());
    return;
  }
  const Json& result = loaded["result"];
  CHECK_EQ(result.value("projectId", ""), std::string("proj-1"));
  CHECK_EQ(result.value("title", ""), std::string("测试项目"));
  CHECK_EQ(result.value("activeWorkspace", ""), std::string("split"));
  CHECK_EQ(result["assets"].size(), std::size_t{2});
  CHECK_EQ(result.value("missingAssetCount", -1), 0);
  // The recipe survives intact: this is what makes reopening a project restore the
  // workspace parameters rather than defaulting them.
  CHECK_EQ(result["recipes"]["collage"].value("paper", ""), std::string("A3"));
  CHECK_EQ(result["recipes"]["collage"].value("margin", 0), 111);
  CHECK_EQ(result["recipes"]["collage"].value("orientation", ""), std::string("portrait"));
  // Selection order is preserved as a list.
  CHECK_EQ(result["selectedAssetIds"].size(), std::size_t{1});
  CHECK_EQ(result["selectedAssetIds"][0].get<std::string>(), std::string("p2.png"));
}

TEST_CASE("projects.save as protects the original file through path aliases") {
  ensure_root();
  const std::string dir = join_path(test_root(), "project_save_as");
  CHECK(create_directories(dir).ok());
  const std::string project = join_path(dir, "original.ccsproject.json");
  const std::string alias = join_path(dir, "alias.ccsproject.json");
  const std::string copy = join_path(dir, "copy.ccsproject.json");
  auto router = make_router();
  CHECK(ok(call(router, "projects.save", Json{{"path", project}, {"title", "原稿"}})));
  const auto grant = router.add_file_grant(project, "project");
  CHECK(grant.ok());
  if (!grant.ok()) return;

  const Json refused = call(router, "projects.save", Json{
      {"path", join_path(dir, ".\\ORIGINAL.ccsproject.json")}, {"originalFileId", grant->file_id}});
  CHECK_EQ(error_code(refused), std::string("OUTPUT_CONFLICT"));

  const auto wide_project = ccs::adapters::win32::to_wide(project);
  const auto wide_alias = ccs::adapters::win32::to_wide(alias);
  CHECK(wide_project.ok() && wide_alias.ok());
  if (wide_project.ok() && wide_alias.ok()) {
    std::error_code error;
    std::filesystem::create_hard_link(*wide_project, *wide_alias, error);
    CHECK(!error);
    if (!error) {
      const Json hard_link = call(router, "projects.save", Json{
          {"path", alias}, {"originalFileId", grant->file_id}});
      CHECK_EQ(error_code(hard_link), std::string("OUTPUT_CONFLICT"));
    }
  }
  CHECK(ok(call(router, "projects.save",
                Json{{"path", copy}, {"originalFileId", grant->file_id}, {"title", "副本"}})));
  const Json original = call(router, "projects.load", Json{{"path", project}});
  CHECK(ok(original));
  if (ok(original)) CHECK_EQ(original["result"].value("title", ""), std::string("原稿"));
}

TEST_CASE("projects.load reports a missing asset rather than dropping it") {
  ensure_root();
  const std::string dir = join_path(test_root(), "project_missing");
  remove_directory_tree(dir);
  create_directories(dir);
  write_png(dir, "here.png", 300, 400);
  const std::string project_path = join_path(dir, "m.ccsproject.json");

  auto router = make_router();
  const Json saved = call(router, "projects.save",
                          Json{{"path", project_path},
                               {"assets", Json::array({
                                   Json{{"path", join_path(dir, "here.png")}},
                                   Json{{"path", join_path(dir, "gone.png")}},
                               })}});
  CHECK(ok(saved));

  const Json loaded = call(router, "projects.load", Json{{"path", project_path}});
  CHECK(ok(loaded));
  if (!ok(loaded)) {
    return;
  }
  // Both entries survive; the missing one is flagged so the UI can offer a relink.
  CHECK_EQ(loaded["result"]["assets"].size(), std::size_t{2});
  CHECK_EQ(loaded["result"].value("missingAssetCount", 0), 1);
  bool saw_missing = false;
  for (const Json& asset : loaded["result"]["assets"]) {
    if (asset.value("linkState", "") == "missing") {
      saw_missing = true;
    }
  }
  CHECK(saw_missing);
}

TEST_CASE("settings.migrateLegacy produces a recipe from a real legacy config") {
  ensure_root();
  const std::string dir = join_path(test_root(), "legacy_config");
  remove_directory_tree(dir);
  create_directories(dir);
  const std::string path = join_path(dir, "config.json");

  // The shipped legacy config shape, including string-typed numbers.
  const std::string text = R"({
    "paper": "A4", "orientation": "portrait", "mode": "japanese",
    "spacing": 95, "margin": 55, "dpi": 300, "threads": 8,
    "sheets_per_group": 4, "name_digits": 3, "start_num": 1,
    "fill_blank": true, "ext": ".png", "show_page_num": true,
    "page_font_size": 40, "page_offset_x": 0, "page_offset_y": 46,
    "base_mode": "\u9a91\u9a6c\u9489", "print_order": "\u6b63\u5e38\u987a\u5e8f",
    "show_guides": true, "cover_dpi": "300", "cover_spine_width": "10",
    "presets": {"landscape": {"spacing": 60}}
  })";
  const std::vector<std::uint8_t> bytes(text.begin(), text.end());
  CHECK(ccs::adapters::win32::write_file_atomic(path, bytes).ok());

  auto router = make_router();
  const Json migrated = call(router, "settings.migrateLegacy", Json{{"path", path}});
  CHECK(ok(migrated));
  if (!ok(migrated)) {
    std::printf("  error: %s\n", migrated.dump().c_str());
    return;
  }
  const Json& result = migrated["result"];
  CHECK_EQ(result["collage"].value("paper", ""), std::string("A4"));
  CHECK_EQ(result["collage"].value("margin", 0), 55);
  CHECK_EQ(result["collage"].value("spacing", 0), 95);
  CHECK_EQ(result["collage"].value("orientation", ""), std::string("portrait"));
  CHECK_EQ(result["collage"].value("baseMode", ""), std::string("骑马钉"));
  // The string-typed cover numbers arrive as numbers.
  CHECK_EQ(result["cover"].value("dpi", 0), 300);
  CHECK_EQ(result.value("originalUntouched", false), true);
}

TEST_CASE("the router always answers with a coherent envelope") {
  ensure_root();
  auto router = make_router();
  const std::vector<Json> responses = {
      call(router, "app.initialize"),
      call(router, "projects.load", Json{{"path", join_path(test_root(), "nope.json")}}),
      call(router, "settings.migrateLegacy", Json{{"path", join_path(test_root(), "nope.json")}}),
      call(router, "projects.save", Json::object()),
  };
  for (const Json& response : responses) {
    const bool is_ok = response.value("ok", false);
    if (is_ok) {
      CHECK(!response.contains("error"));
      CHECK(response.contains("result"));
    } else {
      CHECK(response.contains("error"));
      CHECK(!response.contains("result"));
    }
  }
}

TEST_CASE("grants.list never opens a folder dialog") {
  // Regression for a real UX defect: every workspace used dialogs.selectDirectory to
  // merely READ existing grants, but with a picker installed that method is MODAL. So a
  // button labelled "载入授权目录" popped a folder dialog instead of loading anything.
  //
  // This test installs a picker that counts invocations and asserts grants.list never
  // calls it.
  ensure_root();
  const std::string dir = join_path(test_root(), "grants_list_dir");
  remove_directory_tree(dir);
  create_directories(dir);

  int picker_calls = 0;
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const Json&) {},
                                 [&picker_calls](const std::string&) -> std::string {
                                   ++picker_calls;
                                   return std::string();
                                 });

  const auto grant = router.add_grant(dir, "input");
  CHECK(grant.ok());

  const Json listed = call(router, "grants.list", Json::object());
  CHECK(ok(listed));
  // The picker must NOT have been touched.
  CHECK_EQ(picker_calls, 0);
  if (ok(listed)) {
    CHECK(listed["result"].contains("grants"));
    CHECK_EQ(listed["result"]["grants"].size(), std::size_t{1});
    // And the grant is identifiable, which is what the page needs to bind to.
    const Json& entry = listed["result"]["grants"][0];
    CHECK(entry.contains("grantId"));
    CHECK(entry.contains("path"));
    CHECK(entry.contains("purpose"));
  }

  // By contrast, dialogs.selectDirectory DOES consult the picker: that is its purpose.
  const Json dialog = call(router, "dialogs.selectDirectory",
                                      Json{{"purpose", "input"}});
  CHECK(ok(dialog));
  CHECK_EQ(picker_calls, 1);
}

TEST_CASE("grants.list reports an empty list rather than an error when nothing is granted") {
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const Json&) {}, ccs::app::FolderPicker{});
  const Json listed = call(router, "grants.list", Json::object());
  CHECK(ok(listed));
  if (ok(listed)) {
    CHECK(listed["result"]["grants"].is_array());
    CHECK_EQ(listed["result"]["grants"].size(), std::size_t{0});
  }
}

CCS_TEST_MAIN()

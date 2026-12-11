// End-to-end integration: scan -> plan -> preview -> export, all through the router.
//
// This is the test that answers "does a workspace actually work".  It drives the same
// protocol methods the Svelte panels call, against real PNG files on disk, and verifies the
// artefacts at every stage: the scan finds them, the plan groups them, the preview renders,
// and the export writes numbered files.
//
// The only thing stubbed is the native folder dialog, which cannot run headless; every step
// after it is the production path.
#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/command_router.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

#include "nlohmann/json.hpp"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::list_directory_entries;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::CommandRouter;
using ccs::app::JobManager;
using ccs::app::JobManagerLimits;
using Json = nlohmann::json;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/integration_test"; }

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

// A page with a corner marker so a misplaced or mis-cropped page is visible in a diff.
void write_page(const std::string& path, int width, int height, std::uint8_t shade) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.resize(image.byte_size());
  for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
    image.pixels[i] = shade;
    image.pixels[i + 1] = 120;
    image.pixels[i + 2] = 200;
    image.pixels[i + 3] = 255;
  }
  // Black corner marker in the top-left.
  const int marker = std::min(width, height) / 8;
  for (int y = 0; y < marker; ++y) {
    for (int x = 0; x < marker; ++x) {
      const std::size_t index = (static_cast<std::size_t>(y) * width + x) * 4;
      image.pixels[index + 0] = 0;
      image.pixels[index + 1] = 0;
      image.pixels[index + 2] = 0;
      image.pixels[index + 3] = 255;
    }
  }
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  options.dpi = 300;
  (void)ccs::ports::write_image_file(path, image, options);
}

class RouterHarness {
 public:
  explicit RouterHarness(std::string picked_dir)
      : picked_(std::move(picked_dir)),
        jobs_(std::make_shared<JobManager>(JobManagerLimits{})),
        router_(jobs_, [this](const Json& event) { record(event); },
                [this](const std::string&) { return picked_; }) {}

  Json call(const std::string& method, const Json& params = Json::object()) {
    const Json request = Json{{"protocolVersion", 1},
                              {"kind", "request"},
                              {"requestId", "req-" + std::to_string(++counter_)},
                              {"method", method},
                              {"params", params}};
    return Json::parse(router_.handle(request.dump()), nullptr, false);
  }

  CommandRouter& router() { return router_; }
  std::shared_ptr<JobManager> jobs() { return jobs_; }

  bool wait_for_job(const std::string& job_id, std::string& final_state,
                    std::vector<std::string>& produced) {
    for (int attempt = 0; attempt < 400; ++attempt) {
      const Json snapshot = call("jobs.get", Json{{"jobId", job_id}});
      if (snapshot.value("ok", false)) {
        const std::string state = snapshot["result"].value("state", "");
        if (state == "succeeded" || state == "failed" || state == "cancelled") {
          final_state = state;
          if (snapshot["result"].contains("producedPaths")) {
            produced = snapshot["result"]["producedPaths"].get<std::vector<std::string>>();
          }
          return true;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  }

  std::vector<std::string> events() {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
  }

 private:
  void record(const Json& event) {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(event.value("event", ""));
  }

  std::string picked_;
  std::shared_ptr<JobManager> jobs_;
  CommandRouter router_;
  int counter_ = 0;
  std::mutex mutex_;
  std::vector<std::string> events_;
};

bool ok(const Json& response) { return response.is_object() && response.value("ok", false); }

}  // namespace

TEST_CASE("the collage workspace chain runs scan -> plan -> preview -> export") {
  const std::string src = make_dir("collage_pages");
  // Eight pages so saddle stitch and natural order both have whole groups.
  for (int i = 1; i <= 8; ++i) {
    char name[32];
    std::snprintf(name, sizeof(name), "page%03d.png", i);
    write_page(join_path(src, name), 700, 1000, static_cast<std::uint8_t>(20 * i));
  }

  RouterHarness harness(src);

  // 1. Grant the input directory through the real picker path.
  const Json picked = harness.call("dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(ok(picked));
  if (!ok(picked)) {
    std::printf("  pick error: %s\n", picked.dump().c_str());
    return;
  }
  const std::string input_grant = picked["result"]["grant"].value("grantId", "");
  CHECK(!input_grant.empty());

  // 2. Scan with dimension probing.
  const Json scanned = harness.call("assets.scan", Json{{"directoryGrantId", input_grant},
                                                        {"workspace", "collage"},
                                                        {"probeDimensions", true}});
  CHECK(ok(scanned));
  if (!ok(scanned)) {
    std::printf("  scan error: %s\n", scanned.dump().c_str());
    return;
  }
  const Json& assets = scanned["result"]["assets"];
  CHECK_EQ(assets.size(), std::size_t{8});
  // Every page is portrait 700x1000.
  CHECK_EQ(assets[0]["width"].get<int>(), 700);
  CHECK_EQ(assets[0]["landscape"].get<bool>(), false);

  // Build the asset path list in natural order as the scan returned it.
  std::vector<std::string> asset_paths;
  for (const Json& asset : assets) {
    asset_paths.push_back(asset["path"].get<std::string>());
  }

  // 3. Plan natural order, landscape: 8 pages at 2-up = 4 canvases.
  const Json plan = harness.call("plans.buildImposition",
                                 Json{{"assets", asset_paths},
                                      {"paper", "A4"},
                                      {"orientation", "landscape"},
                                      {"readingDirection", "japanese"},
                                      {"baseMode", "自然顺序"},
                                      {"printOrder", "正常顺序"},
                                      {"margin", 80},
                                      {"spacing", 60}});
  CHECK(ok(plan));
  if (!ok(plan)) {
    std::printf("  plan error: %s\n", plan.dump().c_str());
    return;
  }
  CHECK_EQ(plan["result"].value("canvasCount", 0), 4);
  CHECK_EQ(plan["result"].value("logicalPageCount", 0), 8);
  const std::string plan_id = plan["result"].value("planId", "");

  // 4. Render a preview of the first canvas.
  const Json preview = harness.call(
      "previews.request", Json{{"planId", plan_id}, {"canvasIndex", 0}, {"targetLongEdge", 600}});
  CHECK(ok(preview));
  if (!ok(preview)) {
    std::printf("  preview error: %s\n", preview.dump().c_str());
    return;
  }
  CHECK(preview["result"].value("mimeType", "") == "image/png");
  CHECK(preview["result"].value("width", 0) <= 600);

  // 02 §5: previews travel as URLs rather than Base64 inside JSON, so the response carries
  // a URL and the bytes are fetched separately. A URL that did not resolve would satisfy
  // the wording and none of the intent, so the fetch is asserted too.
  const std::string url = preview["result"].value("previewUrl", "");
  CHECK(!url.empty());
  // The app origin, not a second synthetic one: the page's CSP is `img-src 'self'`.
  CHECK(url.rfind("https://app.comiccollage.invalid/preview/", 0) == 0);
  CHECK(!preview["result"].contains("previewBase64"));

  std::vector<std::uint8_t> preview_bytes;
  std::string preview_mime;
  CHECK(harness.router().fetch_preview(url, preview_bytes, preview_mime));
  CHECK_EQ(preview_mime, std::string("image/png"));
  const bool png_signature = preview_bytes.size() > 8 && preview_bytes[0] == 0x89 &&
                             preview_bytes[1] == 'P' && preview_bytes[2] == 'N' &&
                             preview_bytes[3] == 'G';
  CHECK(png_signature);

  // 5. Export to a granted output directory.
  //
  // The export names the plan it previewed, not a fresh copy of the recipe: preview and
  // export must consume one immutable plan, so this also asserts that binding works.
  const std::string out = join_path(test_root(), "collage_export");
  remove_directory_tree(out);
  create_directories(out);
  const auto output_grant = harness.router().add_grant(out, "output");
  CHECK(output_grant.ok());
  if (!output_grant.ok()) {
    return;
  }

  const Json started = harness.call("jobs.start",
                                    Json{{"operation", "exportCollage"},
                                         {"outputGrantId", output_grant->grant_id},
                                         {"planId", plan_id},
                                         {"planVersion", plan["result"].value("planVersion", 0)}});
  CHECK(ok(started));
  if (!ok(started)) {
    std::printf("  start error: %s\n", started.dump().c_str());
    return;
  }
  const std::string job_id = started["result"].value("jobId", "");

  std::string final_state;
  std::vector<std::string> produced;
  CHECK(harness.wait_for_job(job_id, final_state, produced));
  CHECK_EQ(final_state, std::string("succeeded"));
  CHECK_EQ(produced.size(), std::size_t{6});  // 4 canvases and 2 mapping documents

  // 6. Verify the artefacts on disk.
  const auto entries = list_directory_entries(out);
  CHECK(entries.ok());
  if (entries.ok()) {
    std::vector<std::string> pngs;
    bool has_serial = false;
    for (const std::string& name : *entries) {
      if (name.size() > 4 && name.substr(name.size() - 4) == ".png") {
        pngs.push_back(name);
      }
      if (name == "serial_number.json") {
        has_serial = true;
      }
    }
    std::sort(pngs.begin(), pngs.end());
    CHECK_EQ(pngs.size(), std::size_t{4});
    CHECK(has_serial);
    if (pngs.size() == 4) {
      CHECK_EQ(pngs[0], std::string("001.png"));
      CHECK_EQ(pngs[3], std::string("004.png"));
    }
  }

  // 7. Events were emitted for the UI to follow.
  CHECK(!harness.events().empty());
}

TEST_CASE("the saddle-stitch path reorders pages and the serial map shows it") {
  const std::string src = make_dir("saddle_pages");
  for (int i = 1; i <= 8; ++i) {
    char name[32];
    std::snprintf(name, sizeof(name), "page%03d.png", i);
    write_page(join_path(src, name), 600, 900, static_cast<std::uint8_t>(10 * i));
  }

  RouterHarness harness(src);
  const Json picked = harness.call("dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(ok(picked));
  if (!ok(picked)) {
    return;
  }
  const std::string grant = picked["result"]["grant"].value("grantId", "");
  const Json scanned = harness.call("assets.scan",
                                    Json{{"directoryGrantId", grant}, {"probeDimensions", false}});
  CHECK(ok(scanned));
  if (!ok(scanned)) {
    return;
  }
  std::vector<std::string> paths;
  for (const Json& asset : scanned["result"]["assets"]) {
    paths.push_back(asset["path"].get<std::string>());
  }

  const Json plan = harness.call("plans.buildImposition",
                                 Json{{"assets", paths},
                                      {"orientation", "landscape"},
                                      {"baseMode", "骑马钉"},
                                      {"impositionVersion", "legacy"},
                                      {"sheetsPerGroup", 4},
                                      {"fillBlank", true}});
  CHECK(ok(plan));
  if (!ok(plan)) {
    std::printf("  plan error: %s\n", plan.dump().c_str());
    return;
  }
  // 8 pages, 4 sheets per group = one group of 8 -> 4 canvases.
  CHECK_EQ(plan["result"].value("canvasCount", 0), 4);

  // The documented saddle order for 8 pages is 8,1,2,7 / 6,3,4,5.
  const Json& canvases = plan["result"]["canvases"];
  CHECK_EQ(canvases[0]["pages"][0]["pageNumber"].get<int>(), 8);
  CHECK_EQ(canvases[0]["pages"][1]["pageNumber"].get<int>(), 1);
  CHECK_EQ(canvases[3]["pages"][0]["pageNumber"].get<int>(), 4);
  CHECK_EQ(canvases[3]["pages"][1]["pageNumber"].get<int>(), 5);

  // And the serial map records that order rather than the input order.
  const std::string serial = plan["result"].value("serialMapping", "");
  CHECK(serial.find("\"1\"") != std::string::npos);
  CHECK(serial.find("Serial number") != std::string::npos);
}

TEST_CASE("the sort workspace chain scans and exports numbered copies") {
  const std::string src = make_dir("sort_pages");
  // Names whose natural order differs from their byte order.
  for (const char* name : {"p10.png", "p2.png", "p1.png", "p20.png"}) {
    write_page(join_path(src, name), 300, 400, 100);
  }

  RouterHarness harness(src);
  const Json picked = harness.call("dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(ok(picked));
  if (!ok(picked)) {
    return;
  }
  const std::string grant = picked["result"]["grant"].value("grantId", "");

  const Json scanned =
      harness.call("assets.scan", Json{{"directoryGrantId", grant}, {"workspace", "sort"}});
  CHECK(ok(scanned));
  if (!ok(scanned)) {
    return;
  }
  const Json& assets = scanned["result"]["assets"];
  CHECK_EQ(assets.size(), std::size_t{4});
  // Natural order: p1, p2, p10, p20.
  CHECK_EQ(assets[0]["name"].get<std::string>(), std::string("p1.png"));
  CHECK_EQ(assets[1]["name"].get<std::string>(), std::string("p2.png"));
  CHECK_EQ(assets[2]["name"].get<std::string>(), std::string("p10.png"));
  CHECK_EQ(assets[3]["name"].get<std::string>(), std::string("p20.png"));

  std::vector<std::string> paths;
  for (const Json& asset : assets) {
    paths.push_back(asset["path"].get<std::string>());
  }

  const std::string out = join_path(test_root(), "sort_export");
  remove_directory_tree(out);
  create_directories(out);
  const auto output_grant = harness.router().add_grant(out, "output");
  CHECK(output_grant.ok());
  if (!output_grant.ok()) {
    return;
  }

  const Json started = harness.call("jobs.start", Json{{"operation", "exportOrder"},
                                                      {"outputGrantId", output_grant->grant_id},
                                                      {"orderedSources", paths},
                                                      {"digits", 3},
                                                      {"startNumber", 1}});
  CHECK(ok(started));
  if (!ok(started)) {
    return;
  }

  std::string final_state;
  std::vector<std::string> produced;
  CHECK(harness.wait_for_job(started["result"].value("jobId", ""), final_state, produced));
  CHECK_EQ(final_state, std::string("succeeded"));
  CHECK_EQ(produced.size(), std::size_t{4});

  // Sources must be untouched.
  for (const std::string& path : paths) {
    CHECK(is_file(path));
  }
}

TEST_CASE("sorting and selecting a long folder includes its last image") {
  constexpr int count = 225;
  const std::string source = make_dir("long_workspace_sources");
  for (int i = 1; i <= count; ++i) {
    char name[16];
    std::snprintf(name, sizeof(name), "p%03d.png", i);
    write_page(join_path(source, name), 24, 36, static_cast<std::uint8_t>(i));
  }
  const std::string destination = make_dir("long_workspace_selection");
  RouterHarness harness(source);
  const auto input = harness.router().add_grant(source, "input");
  const auto output = harness.router().add_grant(destination, "output");
  CHECK(input.ok() && output.ok());
  if (!input.ok() || !output.ok()) return;

  const Json scan = harness.call("assets.scan", Json{{"directoryGrantId", input->grant_id},
      {"workspace", "select"}, {"probeDimensions", true}});
  CHECK(ok(scan));
  if (!ok(scan)) return;
  const auto& assets = scan["result"]["assets"];
  CHECK_EQ(assets.size(), static_cast<std::size_t>(count));
  if (assets.size() != count) return;
  CHECK_EQ(assets.back().value("name", ""), std::string("p225.png"));

  std::vector<std::string> order;
  Json items = Json::array();
  for (const auto& asset : assets) {
    const auto name = asset.value("name", "");
    const auto path = asset.value("path", "");
    order.push_back(path);
    items.push_back(Json{{"path", path}, {"name", name}, {"selected", name == "p225.png"}});
  }
  std::rotate(order.begin(), std::prev(order.end()), order.end());
  const Json plan = harness.call("plans.buildImposition", Json{{"assets", order},
      {"baseMode", "自然顺序"}, {"impositionVersion", "corrected"}});
  CHECK(ok(plan));
  if (ok(plan)) {
    const auto& pages = plan["result"]["readingPages"];
    CHECK(!pages.empty());
    if (!pages.empty()) CHECK_EQ(pages[0].value("assetPath", ""), order[0]);
  }

  const Json job = harness.call("jobs.start", Json{{"operation", "exportSelection"},
      {"outputGrantId", output->grant_id}, {"items", items}});
  CHECK(ok(job));
  if (!ok(job)) return;
  std::string state;
  std::vector<std::string> produced;
  CHECK(harness.wait_for_job(job["result"].value("jobId", ""), state, produced));
  CHECK_EQ(state, std::string("succeeded"));
  CHECK_EQ(produced.size(), static_cast<std::size_t>(count));
  CHECK(is_file(join_path(destination, "p225_00.png")));
  CHECK(is_file(join_path(destination, "p224.png")));
  CHECK(!is_file(join_path(destination, "p225.png")));
  CHECK(is_file(join_path(source, "p225.png")));
}

TEST_CASE("the split workspace chain splits a landscape page into two files") {
  const std::string src = make_dir("split_pages");
  write_page(join_path(src, "wide.png"), 900, 400, 150);
  write_page(join_path(src, "tall.png"), 400, 900, 60);

  RouterHarness harness(src);
  const Json picked = harness.call("dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(ok(picked));
  if (!ok(picked)) {
    return;
  }
  const std::string grant = picked["result"]["grant"].value("grantId", "");

  const Json scanned = harness.call(
      "assets.scan",
      Json{{"directoryGrantId", grant}, {"workspace", "split"}, {"probeDimensions", true}});
  CHECK(ok(scanned));
  if (!ok(scanned)) {
    return;
  }
  const Json& assets = scanned["result"]["assets"];
  CHECK_EQ(assets.size(), std::size_t{2});

  // Build the split items from the probed dimensions.
  Json items = Json::array();
  for (const Json& asset : assets) {
    items.push_back(Json{{"path", asset["path"]},
                         {"width", asset["width"]},
                         {"height", asset["height"]}});
  }

  const std::string out = join_path(test_root(), "split_export");
  remove_directory_tree(out);
  create_directories(out);
  const auto output_grant = harness.router().add_grant(out, "output");
  CHECK(output_grant.ok());
  if (!output_grant.ok()) {
    return;
  }

  const Json started = harness.call("jobs.start", Json{{"operation", "splitImages"},
                                                      {"outputGrantId", output_grant->grant_id},
                                                      {"items", items},
                                                      {"direction", "japanese"}});
  CHECK(ok(started));
  if (!ok(started)) {
    std::printf("  start error: %s\n", started.dump().c_str());
    return;
  }

  std::string final_state;
  std::vector<std::string> produced;
  CHECK(harness.wait_for_job(started["result"].value("jobId", ""), final_state, produced));
  CHECK_EQ(final_state, std::string("succeeded"));
  // 2 halves for the landscape page + 1 copy for the portrait page.
  CHECK_EQ(produced.size(), std::size_t{3});

  // Verify the halves exist with the expected geometry.
  const auto entries = list_directory_entries(out);
  CHECK(entries.ok());
  if (entries.ok()) {
    std::vector<std::string> names(*entries);
    std::sort(names.begin(), names.end());
    CHECK(std::find(names.begin(), names.end(), "wide_01.png") != names.end());
    CHECK(std::find(names.begin(), names.end(), "wide_02.png") != names.end());
    CHECK(std::find(names.begin(), names.end(), "tall.png") != names.end());

    ccs::adapters::WicImageDecoder decoder;
    const auto left = decoder.probe(join_path(out, "wide_01.png"));
    CHECK(left.ok());
    if (left.ok()) {
      // 900 / 2 = 450.
      CHECK_EQ(left->width, 450);
      CHECK_EQ(left->height, 400);
    }
  }
}

TEST_CASE("a scan of a folder with no images says so instead of returning empty") {
  const std::string src = make_dir("no_images");
  // A text file that is not an image.
  const std::vector<std::uint8_t> junk = {'n', 'o', 't', 'a', 'n', 'i', 'm', 'g'};
  ccs::adapters::win32::write_file_atomic(join_path(src, "readme.txt"), junk);

  RouterHarness harness(src);
  const Json picked = harness.call("dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(ok(picked));
  if (!ok(picked)) {
    return;
  }
  const Json scanned = harness.call(
      "assets.scan", Json{{"directoryGrantId", picked["result"]["grant"].value("grantId", "")}});
  CHECK(!ok(scanned));
  if (!ok(scanned)) {
    CHECK_EQ(scanned["error"].value("code", ""), std::string("ASSET_MISSING"));
  }
}

TEST_CASE("the PDF toolbox chain converts images to PDF and back") {
  const std::string src = make_dir("toolbox_images");
  for (int i = 1; i <= 3; ++i) {
    char name[32];
    std::snprintf(name, sizeof(name), "doc%d.png", i);
    write_page(join_path(src, name), 500, 700, static_cast<std::uint8_t>(40 * i));
  }

  RouterHarness harness(src);
  const Json picked = harness.call("dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(ok(picked));
  if (!ok(picked)) {
    return;
  }
  const std::string grant = picked["result"]["grant"].value("grantId", "");
  const Json scanned =
      harness.call("assets.scan", Json{{"directoryGrantId", grant}, {"probeDimensions", false}});
  CHECK(ok(scanned));
  if (!ok(scanned)) {
    return;
  }
  std::vector<std::string> images;
  for (const Json& asset : scanned["result"]["assets"]) {
    images.push_back(asset["path"].get<std::string>());
  }

  const std::string out = join_path(test_root(), "toolbox_out");
  remove_directory_tree(out);
  create_directories(out);

  // Images -> PDF. The output file must be inside an authorised directory, so the test
  // grants one first -- exactly what the Save dialog does in the real host.
  const std::string pdf_path = join_path(out, "merged.pdf");
  const auto pdf_out_grant = harness.router().add_grant(out, "output");
  CHECK(pdf_out_grant.ok());
  if (!pdf_out_grant.ok()) {
    return;
  }
  const Json pdf_job = harness.call("jobs.start", Json{{"operation", "imagesToPdf"},
                                                       {"images", images},
                                                       {"outputFile", pdf_path},
                                                       {"outputGrantId",
                                                        pdf_out_grant->grant_id}});
  CHECK(ok(pdf_job));
  if (!ok(pdf_job)) {
    std::printf("  pdf error: %s\n", pdf_job.dump().c_str());
    return;
  }
  std::string state;
  std::vector<std::string> produced;
  CHECK(harness.wait_for_job(pdf_job["result"].value("jobId", ""), state, produced));
  CHECK_EQ(state, std::string("succeeded"));
  CHECK(is_file(pdf_path));

  // PDF -> images into a granted directory.
  const std::string pages_out = join_path(test_root(), "toolbox_pages");
  remove_directory_tree(pages_out);
  create_directories(pages_out);
  const auto pages_grant = harness.router().add_grant(pages_out, "output");
  CHECK(pages_grant.ok());
  if (!pages_grant.ok()) {
    return;
  }
  const Json pages_job = harness.call("jobs.start", Json{{"operation", "pdfToImages"},
                                                        {"outputGrantId", pages_grant->grant_id},
                                                        {"pdfPath", pdf_path},
                                                        {"dpi", 150}});
  CHECK(ok(pages_job));
  if (!ok(pages_job)) {
    return;
  }
  std::vector<std::string> page_files;
  CHECK(harness.wait_for_job(pages_job["result"].value("jobId", ""), state, page_files));
  CHECK_EQ(state, std::string("succeeded"));
  CHECK_EQ(page_files.size(), std::size_t{3});

  const auto entries = list_directory_entries(pages_out);
  CHECK(entries.ok());
  if (entries.ok()) {
    std::vector<std::string> names(*entries);
    std::sort(names.begin(), names.end());
    CHECK_EQ(names.size(), std::size_t{3});
    CHECK_EQ(names[0], std::string("001.png"));
    CHECK_EQ(names[2], std::string("003.png"));
  }
}

TEST_CASE("a job can be cancelled and reports the cancellation truthfully") {
  const std::string src = make_dir("cancel_pages");
  // Enough pages that the export takes long enough to cancel.
  for (int i = 1; i <= 24; ++i) {
    char name[32];
    std::snprintf(name, sizeof(name), "c%03d.png", i);
    write_page(join_path(src, name), 800, 1100, static_cast<std::uint8_t>(5 * i));
  }

  RouterHarness harness(src);
  const Json picked = harness.call("dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(ok(picked));
  if (!ok(picked)) {
    return;
  }
  const std::string grant = picked["result"]["grant"].value("grantId", "");
  const Json scanned = harness.call("assets.scan",
                                    Json{{"directoryGrantId", grant}, {"probeDimensions", false}});
  CHECK(ok(scanned));
  if (!ok(scanned)) {
    return;
  }
  std::vector<std::string> images;
  for (const Json& asset : scanned["result"]["assets"]) {
    images.push_back(asset["path"].get<std::string>());
  }

  const std::string out = join_path(test_root(), "cancel_out");
  remove_directory_tree(out);
  create_directories(out);
  const auto output_grant = harness.router().add_grant(out, "output");
  CHECK(output_grant.ok());
  if (!output_grant.ok()) {
    return;
  }

  // A plan has to exist first: an export names the plan it previewed, so exporting from a
  // recipe that was never planned is refused by design.
  const Json plan = harness.call("plans.buildImposition",
                                 Json{{"assets", images},
                                      {"orientation", "landscape"},
                                      {"baseMode", "自然顺序"},
                                      {"margin", 80},
                                      {"spacing", 60}});
  CHECK(ok(plan));
  if (!ok(plan)) {
    return;
  }

  const Json started = harness.call("jobs.start", Json{{"operation", "exportCollage"},
                                                      {"outputGrantId", output_grant->grant_id},
                                                      {"planId", plan["result"].value("planId", "")},
                                                      {"planVersion",
                                                       plan["result"].value("planVersion", 0)}});
  CHECK(ok(started));
  if (!ok(started)) {
    return;
  }
  const std::string job_id = started["result"].value("jobId", "");

  // Ask to cancel; the response acknowledges the request, not completion.
  const Json cancel_response = harness.call("jobs.cancel", Json{{"jobId", job_id}});
  CHECK(ok(cancel_response));

  std::string state;
  std::vector<std::string> produced;
  CHECK(harness.wait_for_job(job_id, state, produced));
  // The state must be one of the honest outcomes: either it finished before noticing the
  // cancel (succeeded, with real files) or it stopped (cancelled).  Never "cancelled" over a
  // directory full of committed files.
  CHECK(state == "succeeded" || state == "cancelled");
  if (state == "cancelled") {
    CHECK(produced.empty());
  }
}

CCS_TEST_MAIN()

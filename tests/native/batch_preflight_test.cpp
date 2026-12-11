// P1: the batch page must use the SAME book list and step contracts as the runner.
//
// The defect: the page scanned the batch root with a plain one-level image scan and then
// took `parent directory name` of each image. That misses the real legacy layout
// `root/书A/原文件/001.png` completely (the scan only reads direct files), and when images
// sit loose in the root it invents a book named after the root itself. Meanwhile the page
// predicted each step's output as a generic two-digit folder, which is wrong for the
// terminal `final` step: it sorts into 整理结果 / 隔离项.
//
// These cases build the real layout, assert the preflight agrees with the runner's own
// enumeration, and assert the step contract predicts the real artefacts.
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/batch_pipeline.h"
#include "ccs/app/command_router.h"
#include "ccs/app/job_manager.h"
#include "ccs/ports/image_encode.h"
#include "ccs/protocol/message.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::file_name;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::CommandRouter;
using ccs::app::JobManager;
using ccs::app::JobManagerLimits;

namespace {

using Json = nlohmann::json;

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/batch_preflight_test"; }

bool ensure_root() {
  static bool done = false;
  if (!done) {
    remove_directory_tree(test_root());
    create_directories(test_root());
    done = true;
  }
  return is_directory(test_root());
}

std::string make_dir(const std::string& name) {
  ensure_root();
  const std::string path = join_path(test_root(), name);
  remove_directory_tree(path);
  create_directories(path);
  return path;
}

void write_png(const std::string& dir, const std::string& name, int width, int height) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.assign(image.byte_size(), 120);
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

/** The legacy batch layout: root/<book>/原文件/<images>. */
std::string make_book(const std::string& root, const std::string& name, int images) {
  const std::string book = join_path(root, name);
  const std::string originals = join_path(book, "原文件");
  create_directories(originals);
  for (int i = 1; i <= images; ++i) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%03d.png", i);
    write_png(originals, buffer, 400, 600);
  }
  return book;
}

}  // namespace

TEST_CASE("batch.preflight finds books by 原文件, not by loose images in the root") {
  ensure_root();
  const std::string root = make_dir("batch_books");
  make_book(root, "书A", 3);
  make_book(root, "书B", 2);
  // Loose images in the root must NOT become a book, and a directory without 原文件 must
  // not be counted either -- both were the old page's mistake.
  write_png(root, "loose.png", 300, 400);
  create_directories(join_path(root, "无原文件"));
  write_png(join_path(root, "无原文件"), "x.png", 200, 200);

  Harness harness;
  const auto grant = harness.router.add_grant(root, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const Json preflight = harness.call(
      "batch.preflight",
      Json{{"rootGrantId", grant->grant_id},
           {"steps", Json::array({Json{{"operation", "split"}, {"keep", false}},
                                  Json{{"operation", "comic"}, {"keep", false}},
                                  Json{{"operation", "final"}, {"keep", false}}})}});
  CHECK(Harness::ok(preflight));
  if (!Harness::ok(preflight)) {
    std::printf("  error: %s\n", preflight.dump().c_str());
    return;
  }
  const Json& books = preflight["result"]["books"];
  CHECK_EQ(books.size(), std::size_t{2});
  CHECK_EQ(preflight["result"].value("bookCount", 0), 2);
  // Every book is a directory CONTAINING 原文件, with a real image count.
  for (const Json& book : books) {
    const std::string path = book.value("path", "");
    CHECK(is_directory(join_path(path, "原文件")));
    CHECK(book.value("imageCount", 0) > 0);
  }

  // The preflight agrees with the runner's own enumeration, which is the whole point: the
  // page must show what will run, not a second opinion. Separators are compared through the
  // adapter's canonical form because the test builds its paths as UTF-8 with forward slashes.
  const auto runner_books = ccs::app::list_batch_books(root);
  CHECK(runner_books.ok());
  if (runner_books.ok()) {
    CHECK_EQ(runner_books->size(), books.size());
    const auto canonical = [](const std::string& path) -> std::string {
      const auto absolute = ccs::adapters::win32::absolute_path(path, true);
      return absolute.ok() ? *absolute : path;
    };
    for (std::size_t i = 0; i < runner_books->size() && i < books.size(); ++i) {
      CHECK_EQ(file_name((*runner_books)[i]), books[i].value("name", ""));
      CHECK_EQ(canonical((*runner_books)[i]), canonical(books[i].value("path", "")));
    }
  }
}

TEST_CASE("batch.preflight reports an empty root honestly") {
  ensure_root();
  const std::string root = make_dir("batch_empty");
  write_png(root, "only-loose.png", 100, 100);

  Harness harness;
  const auto grant = harness.router.add_grant(root, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const Json preflight = harness.call(
      "batch.preflight", Json{{"rootGrantId", grant->grant_id}, {"steps", Json::array()}});
  CHECK(Harness::ok(preflight));
  if (!Harness::ok(preflight)) {
    return;
  }
  CHECK_EQ(preflight["result"].value("bookCount", -1), 0);
  // A root with only loose images has no books: the UI must say so instead of inventing one
  // from the root folder's own name.
  CHECK(preflight["result"]["steps"].empty());
  CHECK_EQ(preflight["result"].value("pipelineValid", true), false);
}

TEST_CASE("batch.preflight marks a book without images rather than hiding it") {
  ensure_root();
  const std::string root = make_dir("batch_noimg");
  const std::string book = join_path(root, "空书");
  create_directories(join_path(book, "原文件"));

  Harness harness;
  const auto grant = harness.router.add_grant(root, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const Json preflight = harness.call(
      "batch.preflight", Json{{"rootGrantId", grant->grant_id}, {"steps", Json::array()}});
  CHECK(Harness::ok(preflight));
  if (!Harness::ok(preflight)) {
    return;
  }
  CHECK_EQ(preflight["result"].value("bookCount", -1), 1);
  const Json& without = preflight["result"]["booksWithoutImages"];
  CHECK_EQ(without.size(), std::size_t{1});
  if (!without.empty()) {
    CHECK_EQ(without[0].get<std::string>(), std::string("空书"));
  }
}

TEST_CASE("batch.preflight predicts the real artefacts, including final's two folders") {
  ensure_root();
  const std::string root = make_dir("batch_contracts");
  make_book(root, "书A", 2);

  Harness harness;
  const auto grant = harness.router.add_grant(root, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const Json preflight = harness.call(
      "batch.preflight",
      Json{{"rootGrantId", grant->grant_id},
           {"printOrder", "单页打印"},
           {"steps", Json::array({Json{{"operation", "split"}, {"keep", true}},
                                  Json{{"operation", "comic"}, {"keep", false}},
                                  Json{{"operation", "final"}, {"keep", false}}})}});
  CHECK(Harness::ok(preflight));
  if (!Harness::ok(preflight)) {
    return;
  }
  const Json& steps = preflight["result"]["steps"];
  CHECK_EQ(steps.size(), std::size_t{3});
  if (steps.size() != 3) {
    return;
  }
  // Numbered step outputs are real: 00, 01.
  CHECK_EQ(steps[0]["outputs"][0].get<std::string>(), std::string("00"));
  CHECK_EQ(steps[1]["outputs"][0].get<std::string>(), std::string("01"));
  // The terminal step does NOT write "02": it sorts into two named folders. Predicting a
  // generic numbered directory for it was the visible defect.
  CHECK_EQ(steps[2].value("terminal", false), true);
  CHECK_EQ(steps[2]["outputs"][0].get<std::string>(), std::string("整理结果"));
  CHECK_EQ(steps[2]["outputs"][1].get<std::string>(), std::string("隔离项"));
  // Type contracts travel with the steps so the page can explain a rejection.
  CHECK_EQ(steps[1].value("produces", ""), std::string("groupedImageSet"));
  CHECK(!steps[0]["accepts"].empty());
  CHECK_EQ(preflight["result"].value("pipelineValid", false), true);
}

TEST_CASE("batch.preflight rejects an illegal step chain and names the step") {
  ensure_root();
  const std::string root = make_dir("batch_badchain");
  make_book(root, "书A", 2);

  Harness harness;
  const auto grant = harness.router.add_grant(root, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  // final is terminal: a step after it is illegal, and the runner must reject it too.
  const Json preflight = harness.call(
      "batch.preflight",
      Json{{"rootGrantId", grant->grant_id},
           {"steps", Json::array({Json{{"operation", "final"}, {"keep", false}},
                                  Json{{"operation", "split"}, {"keep", false}}})}});
  CHECK(Harness::ok(preflight));
  if (!Harness::ok(preflight)) {
    return;
  }
  CHECK_EQ(preflight["result"].value("pipelineValid", true), false);
  const Json& problems = preflight["result"]["problems"];
  CHECK(!problems.empty());
  if (!problems.empty()) {
    CHECK(problems[0].get<std::string>().find("终结") != std::string::npos);
  }

  // A type mismatch is caught too: PDF output cannot feed a step that wants images.
  const Json mismatch = harness.call(
      "batch.preflight",
      Json{{"rootGrantId", grant->grant_id},
           {"steps", Json::array({Json{{"operation", "pdf"}, {"keep", false}},
                                  Json{{"operation", "comic"}, {"keep", false}}})}});
  CHECK(Harness::ok(mismatch));
  if (!Harness::ok(mismatch)) {
    return;
  }
  CHECK_EQ(mismatch["result"].value("pipelineValid", true), false);
}

TEST_CASE("batch.preflight refuses an unauthorised root") {
  Harness harness;
  const Json refused =
      harness.call("batch.preflight", Json{{"rootGrantId", "grant-nope"}, {"steps", Json::array()}});
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("PERMISSION_DENIED"));
}

CCS_TEST_MAIN()


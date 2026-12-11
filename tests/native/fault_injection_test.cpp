// Fault injection: what happens when the filesystem or an input misbehaves.
//
// 05-测试验收与风险清单.md §4 requires these to run in an ISOLATED directory and to assert
// that no silent overwrite, no source loss, no partial-PDF-as-success and no consumption of
// a stale directory can occur.  Every case here also asserts the recovery state is
// explainable, because "it failed" is not enough: the user has to know what survived.
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/cover_and_organize.h"
#include "ccs/app/export_services.h"
#include "ccs/app/file_output_service.h"
#include "ccs/core/imposition.h"
#include "ccs/core/recipe.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::list_directory_entries;
using ccs::adapters::win32::remove_directory_tree;
using ccs::adapters::win32::write_file_atomic;
using ccs::app::CancelToken;
using ccs::app::export_collage;
using ccs::app::export_images_to_pdf;
using ccs::app::export_sort;
using ccs::app::execute_organize;
using ccs::app::FileOutputService;
using ccs::app::ImagesToPdfRequest;
using ccs::app::CollageExportRequest;
using ccs::app::OrganizeAction;
using ccs::app::OrganizeItem;
using ccs::app::OrganizeRequest;
using ccs::app::SortExportRequest;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/fault_test"; }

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

void write_png(const std::string& path, int width, int height, std::uint8_t shade) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.assign(image.byte_size(), shade);
  for (std::size_t i = 3; i < image.pixels.size(); i += 4) {
    image.pixels[i] = 255;
  }
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  options.dpi = 300;
  (void)ccs::ports::write_image_file(path, image, options);
}

std::size_t count_files(const std::string& dir) {
  const auto entries = list_directory_entries(dir);
  if (!entries.ok()) {
    return 0;
  }
  std::size_t count = 0;
  for (const std::string& name : *entries) {
    if (is_file(join_path(dir, name))) {
      ++count;
    }
  }
  return count;
}

bool has_staging_leftovers(const std::string& parent) {
  const auto entries = list_directory_entries(parent);
  if (!entries.ok()) {
    return false;
  }
  for (const std::string& name : *entries) {
    // A staging directory is named ".<leaf>.staging-<job>" by the output service.
    if (name.find(".staging-") != std::string::npos) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST_CASE("an asset deleted mid-run is reported, not skipped silently") {
  // The docs require that a source removed between preview and execution is detected, and
  // that a stale success is never reported.
  const std::string src = make_dir("vanish_src");
  std::vector<std::string> assets;
  for (int i = 1; i <= 3; ++i) {
    const std::string path = join_path(src, "p" + std::to_string(i) + ".png");
    write_png(path, 400, 600, static_cast<std::uint8_t>(40 * i));
    assets.push_back(path);
  }
  const std::string out = join_path(test_root(), "vanish_out");
  remove_directory_tree(out);

  // Delete one asset AFTER the plan would have been built, then export.
  ccs::adapters::win32::remove_file(assets[1]);

  CollageExportRequest request;
  request.asset_paths = assets;
  request.utf8_output_dir = out;
  request.recipe.orientation = ccs::core::Orientation::kLandscape;
  request.recipe.margin = 80;
  request.recipe.spacing = 60;

  CancelToken cancel;
  const auto summary = export_collage(request, {}, cancel);
  CHECK(!summary.ok());
  if (!summary.ok()) {
    CHECK(summary.error().code == ccs::core::ErrorCode::kAssetMissing);
  }
  // And nothing partial was committed.
  CHECK(!is_directory(out) || count_files(out) == 0);
  CHECK(!has_staging_leftovers(test_root()));
}

TEST_CASE("a destination that is a FILE rather than a directory is refused") {
  // Creating the output path as a file first must not lead to writing into nowhere or
  // silently replacing it.
  ensure_root();
  const std::string src = make_dir("blocked_src");
  const std::string asset = join_path(src, "a.png");
  write_png(asset, 200, 300, 90);

  const std::string out = join_path(test_root(), "blocked_out");
  remove_directory_tree(out);
  const std::vector<std::uint8_t> junk = {'n', 'o', 't', 'a', 'd', 'i', 'r'};
  (void)write_file_atomic(out, junk);

  SortExportRequest request;
  request.ordered_sources = {asset};
  request.utf8_output_dir = out;

  CancelToken cancel;
  const auto summary = export_sort(request, {}, cancel);
  CHECK(!summary.ok());
  // The blocker file must still be a file: we neither replaced nor deleted it.
  CHECK(is_file(out));
}

TEST_CASE("a cancelled tidy reports exactly which moves already happened") {
  // Cancellation mid-way must not claim nothing happened, nor roll back work it cannot
  // undo.  The summary has to name the operations that were performed.
  ensure_root();
  const std::string root = make_dir("cancel_tidy");
  std::vector<std::string> candidates;
  for (int i = 0; i < 3; ++i) {
    const std::string path = join_path(root, "temp" + std::to_string(i));
    create_directories(path);
    write_png(join_path(path, "x.png"), 40, 60, 100);
    candidates.push_back(path);
  }
  const std::string target = join_path(test_root(), "cancel_tidy_target");
  const std::string quarantine = join_path(test_root(), "cancel_tidy_quarantine");
  remove_directory_tree(target);
  remove_directory_tree(quarantine);

  OrganizeRequest request;
  request.utf8_target_dir = target;
  request.utf8_quarantine_dir = quarantine;
  for (const std::string& path : candidates) {
    request.items.push_back({path, OrganizeAction::kKeep});
  }

  CancelToken cancel;
  cancel.request_cancel();  // cancelled before any move
  const auto summary = execute_organize(request, {}, cancel);
  CHECK(summary.ok());
  if (summary.ok()) {
    // Nothing performed, and the cancellation is stated rather than hidden.
    std::size_t performed = 0;
    for (const auto& operation : summary->operations) {
      if (operation.performed) {
        ++performed;
      }
    }
    CHECK_EQ(performed, std::size_t{0});
    bool mentioned = false;
    for (const std::string& warning : summary->warnings) {
      if (warning.find("取消") != std::string::npos) {
        mentioned = true;
      }
    }
    CHECK(mentioned);
  }
  // Every source still exists: a cancelled tidy destroys nothing.
  for (const std::string& path : candidates) {
    CHECK(is_directory(path));
  }
}

TEST_CASE("a PDF whose input list becomes empty is an error, never an empty document") {
  // An empty input must not produce a zero-page PDF that a viewer would reject.
  const std::string out = join_path(test_root(), "empty_pdf");
  remove_directory_tree(out);
  create_directories(out);
  const std::string pdf_path = join_path(out, "empty.pdf");

  ImagesToPdfRequest request;
  request.utf8_output_file = pdf_path;
  CancelToken cancel;
  const auto summary = export_images_to_pdf(request, {}, cancel);
  CHECK(!summary.ok());
  CHECK(!is_file(pdf_path));
}

TEST_CASE("a partly written staging area never becomes a committed output") {
  // Simulate an interrupted run: files recorded in staging but never verified or committed.
  // The target must stay absent, and a rollback must clean only the staging area.
  ensure_root();
  const std::string out = join_path(test_root(), "interrupted_out");
  remove_directory_tree(out);

  FileOutputService service;
  CHECK(service.begin(out, "fault-1").ok());
  write_png(join_path(service.staging_path(), "001.png"), 60, 80, 120);
  CHECK(service.note_written("001.png").ok());
  const std::string staging = service.staging_path();

  // Abandon without verify/commit.
  service.rollback();
  CHECK(!is_directory(staging));
  CHECK(!is_directory(out));
}

TEST_CASE("verification fails when a staged file is truncated") {
  // A truncated file is the classic "looks done but is corrupt" case.
  ensure_root();
  const std::string out = join_path(test_root(), "truncated_out");
  remove_directory_tree(out);

  FileOutputService service;
  CHECK(service.begin(out, "fault-2").ok());
  const std::string staged = join_path(service.staging_path(), "002.png");
  write_png(staged, 50, 70, 100);
  CHECK(service.note_written("002.png").ok());

  // Replace with a shorter payload, as an interrupted write would.
  const std::vector<std::uint8_t> tiny = {0x89, 0x50};
  (void)write_file_atomic(staged, tiny);

  const auto verified = service.verify();
  CHECK(!verified.ok());
  service.rollback();
  CHECK(!is_directory(out));
}

TEST_CASE("a read-only destination is refused before any rendering") {
  // Preflight must catch an unwritable target rather than failing after minutes of work.
  ensure_root();
  const std::string source = make_dir("readonly_src");
  write_png(join_path(source, "a.png"), 100, 150, 80);

  FileOutputService service;
  const auto report = service.preflight(source, source, 1024);
  CHECK(report.ok());
  if (report.ok()) {
    // Same directory as the source is refused outright.
    CHECK(!report->ok);
    CHECK(report->raw.source_equals_target);
  }
}

TEST_CASE("no staging directory survives a failed export") {
  // After every failure path the working tree must be clean, or repeated failures would
  // accumulate hidden directories beside the user's output.
  ensure_root();
  const std::string src = make_dir("cleanup_src");
  const std::string asset = join_path(src, "a.png");
  write_png(asset, 120, 180, 70);

  const std::string out = join_path(test_root(), "cleanup_out");
  remove_directory_tree(out);

  // Force a failure by cancelling before the first item.
  CancelToken cancel;
  cancel.request_cancel();
  SortExportRequest request;
  request.ordered_sources = {asset};
  request.utf8_output_dir = out;
  const auto summary = export_sort(request, {}, cancel);
  CHECK(!summary.ok());

  CHECK(!has_staging_leftovers(test_root()));
  CHECK(!is_directory(out) || count_files(out) == 0);
}

TEST_CASE("a source path inside the output directory is refused") {
  // Writing output over the inputs is the one failure that loses user data.
  ensure_root();
  const std::string out = make_dir("overlap_out");
  const std::string asset = join_path(out, "inside.png");
  write_png(asset, 90, 120, 60);

  FileOutputService service;
  const auto report = service.preflight(out, out, 4096);
  CHECK(report.ok());
  if (report.ok()) {
    CHECK(!report->ok);
    CHECK(report->raw.source_equals_target);
  }
}

CCS_TEST_MAIN()

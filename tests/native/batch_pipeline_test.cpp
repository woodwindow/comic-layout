// Batch pipeline: type contracts, dependency blocking, per-book isolation, real output.
//
// The legacy pipeline is the documented reliability gap: it inferred each step's input by
// looking for "the highest numbered two-digit directory", so a stale directory from an
// earlier run silently fed a later step, and a failed step did not stop its dependents.
// These tests assert the replacement behaviour.
#include <algorithm>
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/batch_pipeline.h"
#include "ccs/core/recipe.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::list_directory_entries;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::validate_pipeline;
using ccs::app::BatchOperation;
using ccs::app::list_batch_books;
using ccs::app::parse_batch_operation;
using ccs::app::PipelineOptions;
using ccs::app::PipelineStep;
using ccs::app::run_pipeline;
using ccs::app::step_contract;
using ccs::app::CancelToken;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/pipeline_test"; }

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

/** Build a book directory with an 原文件 folder containing `count` pages. */
std::string make_book(const std::string& root, const std::string& name, int count,
                      int width = 400, int height = 600) {
  const std::string book = join_path(root, name);
  const std::string original = join_path(book, "原文件");
  create_directories(original);
  for (int i = 1; i <= count; ++i) {
    char page[32];
    std::snprintf(page, sizeof(page), "page%03d.png", i);
    write_png(join_path(original, page), width, height, static_cast<std::uint8_t>(20 * i));
  }
  return book;
}

std::size_t count_entries(const std::string& dir) {
  const auto entries = list_directory_entries(dir);
  return entries.ok() ? entries->size() : 0;
}

}  // namespace

TEST_CASE("batch operation ids parse from both stable ids and legacy labels") {
  BatchOperation operation;
  CHECK(parse_batch_operation("split", operation));
  CHECK(operation == BatchOperation::kSplit);
  CHECK(parse_batch_operation("分割图片", operation));
  CHECK(operation == BatchOperation::kSplit);
  CHECK(parse_batch_operation("comic", operation));
  CHECK(parse_batch_operation("拼贴图片", operation));
  CHECK(parse_batch_operation("pdf", operation));
  CHECK(parse_batch_operation("PDF生成", operation));
  CHECK(parse_batch_operation("final", operation));
  CHECK(parse_batch_operation("pdf_to_img", operation));
  CHECK(!parse_batch_operation("nonsense", operation));
}

TEST_CASE("step contracts declare their types and final is terminal") {
  CHECK(step_contract(BatchOperation::kSplit).produces == ccs::app::ArtifactType::kImageSet);
  CHECK(step_contract(BatchOperation::kPdf).produces == ccs::app::ArtifactType::kPdfSet);
  CHECK(step_contract(BatchOperation::kPdfToImg).produces == ccs::app::ArtifactType::kImageSet);
  CHECK(step_contract(BatchOperation::kFinal).terminal);
  CHECK(!step_contract(BatchOperation::kSplit).terminal);
}

TEST_CASE("an empty pipeline is rejected") {
  const auto validation = validate_pipeline({});
  CHECK(!validation.ok);
  CHECK(!validation.problems.empty());
}

TEST_CASE("a step placed after the terminal step is rejected") {
  const std::vector<PipelineStep> steps = {
      {BatchOperation::kSplit, false},
      {BatchOperation::kFinal, false},
      {BatchOperation::kPdf, false},  // nothing may follow final
  };
  const auto validation = validate_pipeline(steps);
  CHECK(!validation.ok);
  bool mentioned = false;
  for (const std::string& problem : validation.problems) {
    if (problem.find("终结") != std::string::npos) {
      mentioned = true;
    }
  }
  CHECK(mentioned);
}

TEST_CASE("a type mismatch is caught BEFORE any work runs") {
  // pdf_to_img produces an imageSet, which `pdf` cannot consume: a PDF cannot be turned
  // into a PDF.  The legacy pipeline would have discovered this halfway through a book.
  const std::vector<PipelineStep> steps = {
      {BatchOperation::kPdf, false},
      {BatchOperation::kPdfToImg, false},
      {BatchOperation::kPdf, false},  // pdf_to_img output is images, not PDFs
  };
  const auto validation = validate_pipeline(steps);
  // The third step accepts imageSet, so this chain is actually valid; assert that first.
  CHECK(validation.ok);

  // Now an impossible chain: split -> pdf_to_img, which needs a pdfSet.
  const std::vector<PipelineStep> impossible = {
      {BatchOperation::kSplit, false},
      {BatchOperation::kPdfToImg, false},
  };
  const auto bad = validate_pipeline(impossible);
  CHECK(!bad.ok);
  CHECK(bad.type_mismatch);
  bool mentioned = false;
  for (const std::string& problem : bad.problems) {
    // The message names what the step could not accept: split produces imageSet, and
    // pdf_to_img only accepts pdfSet.
    if (problem.find("imageSet") != std::string::npos) {
      mentioned = true;
    }
  }
  CHECK(mentioned);
}

TEST_CASE("a valid split -> pdf chain runs and produces both outputs") {
  const std::string root = make_dir("valid_chain");
  const std::string book = make_book(root, "book1", 4);
  (void)book;

  const auto books = list_batch_books(root);
  CHECK(books.ok());
  if (books.ok()) {
    CHECK_EQ(books->size(), std::size_t{1});
  }

  const std::vector<PipelineStep> steps = {
      {BatchOperation::kSplit, true},
      {BatchOperation::kPdf, true},
  };
  PipelineOptions options;
  options.collage.orientation = ccs::core::Orientation::kLandscape;
  options.collage.margin = 80;
  options.collage.spacing = 60;

  CancelToken cancel;
  const auto summary = run_pipeline(root, steps, options, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  CHECK_EQ(summary->books.size(), std::size_t{1});
  CHECK_EQ(summary->succeeded_books, 1);
  CHECK_EQ(summary->failed_books, 0);

  const auto& result = summary->books[0];
  CHECK_EQ(result.steps.size(), std::size_t{2});
  CHECK(result.steps[0].succeeded);
  CHECK(result.steps[1].succeeded);
  // The step outputs exist on disk under the book, named 00 and 01.
  CHECK(is_directory(join_path(result.book_directory, "00")));
  CHECK(is_directory(join_path(result.book_directory, "01")));
}

TEST_CASE("a failed step blocks its dependents but the book still records what ran") {
  // Make the first step impossible: an 原文件 folder with a file that looks like an image
  // but cannot be decoded, so the split step fails.
  const std::string root = make_dir("blocked_chain");
  const std::string book = join_path(root, "broken");
  const std::string original = join_path(book, "原文件");
  create_directories(original);
  // A .png name with garbage bytes: accepted by the scan, rejected by the decoder.
  const std::vector<std::uint8_t> junk = {'n', 'o', 't', 'a', 'p', 'n', 'g'};
  (void)ccs::adapters::win32::write_file_atomic(join_path(original, "fake.png"), junk);

  const std::vector<PipelineStep> steps = {
      {BatchOperation::kSplit, false},
      {BatchOperation::kPdf, false},
  };
  PipelineOptions options;
  CancelToken cancel;
  const auto summary = run_pipeline(root, steps, options, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  CHECK_EQ(summary->failed_books, 1);
  const auto& result = summary->books[0];
  CHECK(!result.succeeded);
  // The first step failed; the second is BLOCKED, not attempted.
  CHECK(!result.steps[0].succeeded);
  CHECK(result.steps[1].blocked);
  CHECK(!result.steps[1].succeeded);
  CHECK(result.steps[1].error.find("失败") != std::string::npos);
}

TEST_CASE("one broken book does not stop the others") {
  // The docs require per-book failure isolation: a bad book must not abort the batch.
  const std::string root = make_dir("isolation");
  make_book(root, "good1", 2);
  make_book(root, "good2", 2);
  // A book whose 原文件 contains only undecodable junk.
  const std::string broken = join_path(root, "broken");
  const std::string original = join_path(broken, "原文件");
  create_directories(original);
  const std::vector<std::uint8_t> junk = {'x'};
  (void)ccs::adapters::win32::write_file_atomic(join_path(original, "bad.png"), junk);

  const std::vector<PipelineStep> steps = {{BatchOperation::kPdf, false}};
  PipelineOptions options;
  CancelToken cancel;
  const auto summary = run_pipeline(root, steps, options, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  CHECK_EQ(summary->books.size(), std::size_t{3});
  // Two books succeed, one fails: the failure is isolated.
  CHECK_EQ(summary->succeeded_books, 2);
  CHECK_EQ(summary->failed_books, 1);
}

TEST_CASE("a book with no 原文件 folder is not treated as a book") {
  const std::string root = make_dir("no_original");
  make_book(root, "real", 1);
  create_directories(join_path(root, "notabook"));  // no 原文件 inside

  const auto books = list_batch_books(root);
  CHECK(books.ok());
  if (books.ok()) {
    // Only the folder with 原文件 counts.
    CHECK_EQ(books->size(), std::size_t{1});
  }
}

TEST_CASE("an empty batch root is an explicit error") {
  const std::string root = make_dir("empty_root");
  const std::vector<PipelineStep> steps = {{BatchOperation::kSplit, false}};
  PipelineOptions options;
  CancelToken cancel;
  const auto summary = run_pipeline(root, steps, options, {}, cancel);
  CHECK(!summary.ok());
}

TEST_CASE("a stale two-digit directory is NOT picked up as a step input") {
  // This is the core fix.  The legacy runner would consume whatever the highest-numbered
  // directory contained.  Here a step receives only the previous step's artifacts, so a
  // leftover "05" directory with confusing content changes nothing.
  const std::string root = make_dir("stale_dir");
  const std::string book = make_book(root, "book", 2);
  // Plant a stale directory full of tempting files.
  const std::string stale = join_path(book, "05");
  create_directories(stale);
  write_png(join_path(stale, "stale.png"), 900, 900, 200);

  const std::vector<PipelineStep> steps = {{BatchOperation::kPdf, false}};
  PipelineOptions options;
  CancelToken cancel;
  const auto summary = run_pipeline(root, steps, options, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  CHECK_EQ(summary->succeeded_books, 1);
  // The PDF was produced from the two 原文件 pages, so it has two pages, not the stale one.
  const std::string output = join_path(book, "00");
  CHECK(is_directory(output));

  const auto entries = list_directory_entries(output);
  CHECK(entries.ok());
  if (entries.ok()) {
    CHECK_EQ(entries->size(), std::size_t{1});
    CHECK((*entries)[0] == "合并文档.pdf");
  }
}

TEST_CASE("cancelling the batch stops it and reports what completed") {
  const std::string root = make_dir("cancel_batch");
  make_book(root, "a", 2);
  make_book(root, "b", 2);

  const std::vector<PipelineStep> steps = {{BatchOperation::kPdf, false}};
  PipelineOptions options;
  CancelToken cancel;
  cancel.request_cancel();
  const auto summary = run_pipeline(root, steps, options, {}, cancel);
  CHECK(summary.ok());
  if (summary.ok()) {
    // Nothing ran, and the cancellation is stated rather than hidden.
    CHECK(summary->books.empty());
    bool mentioned = false;
    for (const std::string& warning : summary->warnings) {
      if (warning.find("取消") != std::string::npos) {
        mentioned = true;
      }
    }
    CHECK(mentioned);
  }
}

CCS_TEST_MAIN()

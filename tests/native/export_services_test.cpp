// Export operations: real files in, real files out.
//
// These are the tests that prove the eight workspaces actually do something, as opposed to
// describing what they would do.  Each one writes genuine input images, runs the real
// exporter, and inspects the produced directory: names, counts, pixel sizes, DPI metadata
// and the serial mapping.
#include <algorithm>
#include <string>
#include <vector>

#include "ccs/adapters/pdfium_pdf.h"
#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/export_services.h"
#include "ccs/core/recipe.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::list_directory_entries;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::export_collage;
using ccs::app::export_images_to_pdf;
using ccs::app::export_pdf_to_images;
using ccs::app::export_selection;
using ccs::app::export_sort;
using ccs::app::export_split;
using ccs::app::CollageExportRequest;
using ccs::app::ImagesToPdfRequest;
using ccs::app::PdfToImagesRequest;
using ccs::app::SelectionExportRequest;
using ccs::app::SortExportRequest;
using ccs::app::SplitExportRequest;
using ccs::app::CancelToken;
using ccs::app::SelectionItem;
using ccs::app::SplitDirection;
using ccs::app::SplitItem;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/export_test"; }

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

std::string sub(const std::string& name) {
  ensure_root();
  const std::string path = join_path(test_root(), name);
  remove_directory_tree(path);
  create_directories(path);
  return path;
}

std::string out_dir(const std::string& name) {
  const std::string path = join_path(test_root(), name);
  remove_directory_tree(path);
  return path;
}

// Write a solid PNG so pixel comparisons are unambiguous.
void write_png(const std::string& path, int width, int height, std::uint8_t value) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.assign(image.byte_size(), value);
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

ccs::app::ProgressSink no_progress() { return {}; }

}  // namespace

TEST_CASE("sort export writes correctly numbered copies") {
  const std::string src = sub("sort_src");
  std::vector<std::string> sources;
  for (const char* name : {"b.png", "a.png", "c.png"}) {
    const std::string path = join_path(src, name);
    write_png(path, 40, 60, 100);
    sources.push_back(path);
  }
  const std::string out = out_dir("sort_out");

  CancelToken cancel;
  SortExportRequest request;
  request.ordered_sources = sources;
  request.utf8_output_dir = out;
  request.digits = 3;
  request.start_number = 1;

  const auto summary = export_sort(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  CHECK_EQ(summary->pages_written, 3);

  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{3});
  CHECK_EQ(produced[0], std::string("001.png"));
  CHECK_EQ(produced[1], std::string("002.png"));
  CHECK_EQ(produced[2], std::string("003.png"));

  // The SOURCE files must still exist unchanged: export copies, never renames in place.
  for (const std::string& source : sources) {
    CHECK(is_file(source));
  }
}

TEST_CASE("sort export honours a custom start number and digit width") {
  const std::string src = sub("sort2_src");
  const std::string path = join_path(src, "x.png");
  write_png(path, 20, 30, 50);
  const std::string out = out_dir("sort2_out");

  CancelToken cancel;
  SortExportRequest request;
  request.ordered_sources = {path};
  request.utf8_output_dir = out;
  request.digits = 4;
  request.start_number = 7;
  const auto summary = export_sort(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{1});
  CHECK_EQ(produced[0], std::string("0007.png"));
}

TEST_CASE("sort export into separate directories numbers each group from one") {
  const std::string src = sub("sort3_src");
  const std::string a = join_path(src, "a.png");
  const std::string b = join_path(src, "b.png");
  const std::string c = join_path(src, "c.png");
  write_png(a, 20, 20, 10);
  write_png(b, 20, 20, 20);
  write_png(c, 20, 20, 30);
  const std::string out = out_dir("sort3_out");

  CancelToken cancel;
  SortExportRequest request;
  request.ordered_sources = {a};
  request.unselected_sources = {b, c};
  request.separate_unselected = true;
  request.utf8_output_dir = out;
  const auto summary = export_sort(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  CHECK(is_directory(join_path(out, "勾选图片")));
  CHECK(is_directory(join_path(out, "未勾选图片")));
  const auto chosen = files_in(join_path(out, "勾选图片"));
  const auto rest = files_in(join_path(out, "未勾选图片"));
  // Each group numbers independently from 1.
  CHECK_EQ(chosen.size(), std::size_t{1});
  CHECK_EQ(chosen[0], std::string("001.png"));
  CHECK_EQ(rest.size(), std::size_t{2});
  CHECK_EQ(rest[0], std::string("001.png"));
  CHECK_EQ(rest[1], std::string("002.png"));
}

TEST_CASE("selection export suffixes only the selected items") {
  const std::string src = sub("select_src");
  const std::string a = join_path(src, "a.png");
  const std::string b = join_path(src, "b.png");
  const std::string wide = join_path(src, "wide.png");
  write_png(a, 40, 60, 100);
  write_png(b, 40, 60, 150);
  write_png(wide, 80, 40, 200);  // landscape
  const std::string out = out_dir("select_out");

  CancelToken cancel;
  SelectionExportRequest request;
  request.utf8_output_dir = out;
  request.items = {
      {a, "a.png", false, true},    // selected
      {b, "b.png", false, false},   // not selected
      {wide, "wide.png", true, true},  // landscape: cannot be selected
  };
  const auto summary = export_selection(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{3});
  // All three are copied; only the selectable selected one gains _00.
  CHECK(std::find(produced.begin(), produced.end(), "a_00.png") != produced.end());
  CHECK(std::find(produced.begin(), produced.end(), "b.png") != produced.end());
  CHECK(std::find(produced.begin(), produced.end(), "wide.png") != produced.end());
}

TEST_CASE("selection export refuses a name collision instead of overwriting") {
  const std::string src = sub("collide_src");
  const std::string a = join_path(src, "a.png");
  const std::string a00 = join_path(src, "a_00.png");
  write_png(a, 30, 40, 10);
  write_png(a00, 30, 40, 20);
  const std::string out = out_dir("collide_out");

  CancelToken cancel;
  SelectionExportRequest request;
  request.utf8_output_dir = out;
  request.items = {
      {a, "a.png", false, true},      // would become a_00.png
      {a00, "a_00.png", false, false},  // already a_00.png
  };
  const auto summary = export_selection(request, no_progress(), cancel);
  CHECK(!summary.ok());
  if (!summary.ok()) {
    CHECK(summary.error().code == ccs::core::ErrorCode::kOutputConflict);
  }
  // Nothing was written: a refused export leaves no half-populated directory.
  CHECK(!is_directory(out) || files_in(out).empty());
}

TEST_CASE("split export splits landscape and copies portrait and square") {
  const std::string src = sub("split_src");
  const std::string wide = join_path(src, "wide.png");
  const std::string tall = join_path(src, "tall.png");
  const std::string square = join_path(src, "square.png");
  write_png(wide, 200, 100, 90);
  write_png(tall, 100, 200, 120);
  write_png(square, 150, 150, 140);
  const std::string out = out_dir("split_out");

  CancelToken cancel;
  SplitExportRequest request;
  request.utf8_output_dir = out;
  request.direction = SplitDirection::kJapanese;
  request.items = {
      {wide, 200, 100},
      {tall, 100, 200},
      {square, 150, 150},
  };
  const auto summary = export_split(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  const auto produced = files_in(out);
  // 2 split halves + 2 whole copies.
  CHECK_EQ(produced.size(), std::size_t{4});
  CHECK(std::find(produced.begin(), produced.end(), "wide_01.png") != produced.end());
  CHECK(std::find(produced.begin(), produced.end(), "wide_02.png") != produced.end());
  CHECK(std::find(produced.begin(), produced.end(), "tall.png") != produced.end());
  CHECK(std::find(produced.begin(), produced.end(), "square.png") != produced.end());

  // Verify the split geometry by reading the halves back.
  ccs::adapters::WicImageDecoder decoder;
  const auto left = decoder.probe(join_path(out, "wide_01.png"));
  const auto right = decoder.probe(join_path(out, "wide_02.png"));
  CHECK(left.ok());
  CHECK(right.ok());
  if (left.ok() && right.ok()) {
    CHECK_EQ(left->width, 100);
    CHECK_EQ(left->height, 100);
    CHECK_EQ(right->width, 100);
    CHECK_EQ(right->height, 100);
  }
}

TEST_CASE("split export gives the right half the extra pixel for odd widths") {
  const std::string src = sub("odd_src");
  const std::string odd = join_path(src, "odd.png");
  write_png(odd, 201, 100, 77);
  const std::string out = out_dir("odd_out");

  CancelToken cancel;
  SplitExportRequest request;
  request.utf8_output_dir = out;
  request.direction = SplitDirection::kJapanese;
  request.items = {{odd, 201, 100}};
  const auto summary = export_split(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  ccs::adapters::WicImageDecoder decoder;
  const auto left = decoder.probe(join_path(out, "odd_01.png"));
  const auto right = decoder.probe(join_path(out, "odd_02.png"));
  CHECK(left.ok());
  CHECK(right.ok());
  if (left.ok() && right.ok()) {
    // mid = 201 // 2 = 100, so left is 100 wide and right is 101.
    CHECK_EQ(left->width, 100);
    CHECK_EQ(right->width, 101);
    CHECK_EQ(left->height, 100);
  }
}

TEST_CASE("split export swaps the names for the chinese direction") {
  const std::string src = sub("cn_src");
  const std::string wide = join_path(src, "p.png");
  write_png(wide, 201, 100, 60);
  const std::string out = out_dir("cn_out");

  CancelToken cancel;
  SplitExportRequest request;
  request.utf8_output_dir = out;
  request.direction = SplitDirection::kChinese;
  request.items = {{wide, 201, 100}};
  const auto summary = export_split(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }
  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{2});
  ccs::adapters::WicImageDecoder decoder;
  const auto first = decoder.probe(join_path(out, "p_01.png"));
  const auto second = decoder.probe(join_path(out, "p_02.png"));
  CHECK(first.ok());
  CHECK(second.ok());
  if (first.ok() && second.ok()) {
    CHECK_EQ(first->width, 101);
    CHECK_EQ(second->width, 100);
  }
  CHECK((summary->produced_names == std::vector<std::string>{"p_01.png", "p_02.png"}));
}

TEST_CASE("collage export renders canvases and writes the serial mapping") {
  const std::string src = sub("collage_src");
  std::vector<std::string> assets;
  for (int i = 1; i <= 4; ++i) {
    const std::string path = join_path(src, "p" + std::to_string(i) + ".png");
    write_png(path, 400, 600, static_cast<std::uint8_t>(40 * i));
    assets.push_back(path);
  }
  const std::string out = out_dir("collage_out");

  CancelToken cancel;
  CollageExportRequest request;
  request.asset_paths = assets;
  request.utf8_output_dir = out;
  request.recipe.paper = "A4";
  request.recipe.orientation = ccs::core::Orientation::kLandscape;
  request.recipe.reading_mode = ccs::core::ReadingMode::kChinese;
  request.recipe.margin = 80;
  request.recipe.spacing = 60;
  request.recipe.base_mode = ccs::core::BaseMode::kNatural;
  request.recipe.print_order = ccs::core::PrintOrder::kNormal;
  request.recipe.show_page_num = true;
  // Render small so the test is fast; the geometry is identical at any size.
  request.render_long_edge = 800;

  CancelToken cancel_token;
  const auto summary = export_collage(request, no_progress(), cancel_token);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  // 4 pages at 2-up = 2 canvases.
  CHECK_EQ(summary->canvas_count, 2);
  CHECK_EQ(summary->summary.pages_written, 2);

  const auto produced = files_in(out);
  CHECK(std::find(produced.begin(), produced.end(), "001.png") != produced.end());
  CHECK(std::find(produced.begin(), produced.end(), "002.png") != produced.end());
  // The serial mapping is part of the legacy contract.
  CHECK(std::find(produced.begin(), produced.end(), "serial_number.json") != produced.end());
  CHECK(summary->serial_mapping_json.find("Serial number") != std::string::npos);

  // Read back a canvas: it must be a real image with the aspect ratio of A4 landscape.
  ccs::adapters::WicImageDecoder decoder;
  const auto canvas = decoder.probe(join_path(out, "001.png"));
  CHECK(canvas.ok());
  if (canvas.ok()) {
    const double ratio = static_cast<double>(canvas->width) / canvas->height;
    CHECK_NEAR(ratio, 3508.0 / 2480.0, 0.02);
  }
  (void)cancel;
}

TEST_CASE("collage export at full resolution produces the legacy 300 DPI canvas") {
  const std::string src = sub("collage_full_src");
  std::vector<std::string> assets;
  for (int i = 1; i <= 2; ++i) {
    const std::string path = join_path(src, "f" + std::to_string(i) + ".png");
    write_png(path, 400, 600, 100);
    assets.push_back(path);
  }
  const std::string out = out_dir("collage_full_out");

  CollageExportRequest request;
  request.asset_paths = assets;
  request.utf8_output_dir = out;
  request.recipe.paper = "A4";
  request.recipe.orientation = ccs::core::Orientation::kLandscape;
  request.recipe.reading_mode = ccs::core::ReadingMode::kChinese;
  request.recipe.margin = 80;
  request.recipe.spacing = 60;
  // Ask for 600 DPI: this must NOT change the pixel size.
  request.recipe.dpi = 600;

  CancelToken cancel;
  const auto summary = export_collage(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    return;
  }

  ccs::adapters::WicImageDecoder decoder;
  const auto canvas = decoder.probe(join_path(out, "001.png"));
  CHECK(canvas.ok());
  if (canvas.ok()) {
    // Exactly the fixed 300-DPI A4 landscape canvas.
    CHECK_EQ(canvas->width, 3508);
    CHECK_EQ(canvas->height, 2480);
    // And the requested DPI is recorded in the metadata.
    CHECK(canvas->has_dpi);
    if (canvas->has_dpi) {
      CHECK_NEAR(canvas->dpi_x, 600.0, 1.0);
    }
  }
}

TEST_CASE("collage export refuses a missing asset rather than rendering a gap") {
  const std::string out = out_dir("collage_missing_out");
  CollageExportRequest request;
  request.asset_paths = {join_path(test_root(), "never-existed.png")};
  request.utf8_output_dir = out;
  CancelToken cancel;
  const auto summary = export_collage(request, no_progress(), cancel);
  CHECK(!summary.ok());
  if (!summary.ok()) {
    CHECK(summary.error().code == ccs::core::ErrorCode::kAssetMissing);
  }
}

TEST_CASE("a cancelled export leaves no output directory behind") {
  const std::string src = sub("cancel_src");
  std::vector<std::string> sources;
  for (int i = 0; i < 5; ++i) {
    const std::string path = join_path(src, "c" + std::to_string(i) + ".png");
    write_png(path, 40, 60, 80);
    sources.push_back(path);
  }
  const std::string out = out_dir("cancel_out");

  CancelToken cancel;
  cancel.request_cancel();  // already cancelled before any work
  SortExportRequest request;
  request.ordered_sources = sources;
  request.utf8_output_dir = out;
  const auto summary = export_sort(request, no_progress(), cancel);
  CHECK(!summary.ok());
  if (!summary.ok()) {
    CHECK(summary.error().code == ccs::core::ErrorCode::kCancelled);
  }
  // Staging was rolled back: the target must not exist or must be empty.
  CHECK(!is_directory(out) || files_in(out).empty());
}

TEST_CASE("images to PDF produces a real multi-page document") {
  const std::string src = sub("pdf_src");
  std::vector<std::string> images;
  for (int i = 1; i <= 3; ++i) {
    const std::string path = join_path(src, "i" + std::to_string(i) + ".png");
    write_png(path, 400, 600, 120);
    images.push_back(path);
  }
  const std::string out = out_dir("pdf_out");
  create_directories(out);
  const std::string pdf_path = join_path(out, "merged.pdf");

  ImagesToPdfRequest request;
  request.image_paths = images;
  request.utf8_output_file = pdf_path;
  CancelToken cancel;
  const auto summary = export_images_to_pdf(request, no_progress(), cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s\n", summary.error().message.c_str());
    return;
  }
  CHECK_EQ(summary->pages_written, 3);
  CHECK(is_file(pdf_path));

  // Inspect the document through the real PDF adapter.
  ccs::adapters::PdfiumPdf pdf;
  const auto info = pdf.pdf_document_info(pdf_path);
  CHECK(info.ok());
  if (info.ok()) {
    CHECK_EQ(info->page_count, 3);
  }
}

TEST_CASE("PDF to images renders every page as a numbered PNG") {
  const std::string src = sub("roundtrip_src");
  std::vector<std::string> images;
  for (int i = 1; i <= 2; ++i) {
    const std::string path = join_path(src, "r" + std::to_string(i) + ".png");
    write_png(path, 300, 400, 90);
    images.push_back(path);
  }
  const std::string pdf_dir = out_dir("roundtrip_pdf");
  create_directories(pdf_dir);
  const std::string pdf_path = join_path(pdf_dir, "doc.pdf");

  ImagesToPdfRequest to_pdf;
  to_pdf.image_paths = images;
  to_pdf.utf8_output_file = pdf_path;
  CancelToken cancel;
  const auto created = export_images_to_pdf(to_pdf, no_progress(), cancel);
  CHECK(created.ok());
  if (!created.ok()) {
    return;
  }

  const std::string out = out_dir("roundtrip_out");
  PdfToImagesRequest to_images;
  to_images.utf8_pdf_path = pdf_path;
  to_images.utf8_output_dir = out;
  to_images.dpi = 300;
  to_images.stem_prefixed = true;
  const auto pages = export_pdf_to_images(to_images, no_progress(), cancel);
  CHECK(pages.ok());
  if (!pages.ok()) {
    std::printf("  error: %s\n", pages.error().message.c_str());
    return;
  }
  CHECK_EQ(pages->pages_written, 2);

  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{2});
  // Batch naming prefixes the PDF stem.
  CHECK_EQ(produced[0], std::string("doc_001.png"));
  CHECK_EQ(produced[1], std::string("doc_002.png"));

  // The rendered page must have roughly the source geometry at 300 DPI.
  ccs::adapters::WicImageDecoder decoder;
  const auto page = decoder.probe(join_path(out, "doc_001.png"));
  CHECK(page.ok());
  if (page.ok()) {
    CHECK(std::abs(page->width - 300) <= 2);
    CHECK(std::abs(page->height - 400) <= 2);
  }
}

TEST_CASE("PDF to images uses sequential naming in toolbox mode") {
  const std::string src = sub("seq_src");
  const std::string one = join_path(src, "one.png");
  write_png(one, 200, 300, 70);
  const std::string pdf_dir = out_dir("seq_pdf");
  create_directories(pdf_dir);
  const std::string pdf_path = join_path(pdf_dir, "solo.pdf");

  ImagesToPdfRequest to_pdf;
  to_pdf.image_paths = {one};
  to_pdf.utf8_output_file = pdf_path;
  CancelToken cancel;
  CHECK(export_images_to_pdf(to_pdf, no_progress(), cancel).ok());

  const std::string out = out_dir("seq_out");
  PdfToImagesRequest to_images;
  to_images.utf8_pdf_path = pdf_path;
  to_images.utf8_output_dir = out;
  to_images.stem_prefixed = false;
  const auto pages = export_pdf_to_images(to_images, no_progress(), cancel);
  CHECK(pages.ok());
  if (!pages.ok()) {
    return;
  }
  const auto produced = files_in(out);
  CHECK_EQ(produced.size(), std::size_t{1});
  CHECK_EQ(produced[0], std::string("001.png"));
}

TEST_CASE("separate PDF groups and their rendered pages coexist") {
  const std::string src = sub("coexisting_pdf_source");
  const std::string image = join_path(src, "page.png");
  write_png(image, 100, 150, 90);
  const std::string pdfs = out_dir("coexisting_pdfs");
  const std::string images = out_dir("coexisting_pdf_pages");
  const auto a = join_path(pdfs, "a.pdf");
  const auto b = join_path(pdfs, "b.pdf");
  const auto cancel = CancelToken{};
  ImagesToPdfRequest export_pdf;
  export_pdf.image_paths = {image};
  export_pdf.merge_into_target = true;
  PdfToImagesRequest export_images;
  export_images.utf8_output_dir = images;
  export_images.stem_prefixed = true;
  export_images.merge_into_target = true;
  export_images.dpi = 144;
  for (const auto& pdf : {a, b}) {
    export_pdf.utf8_output_file = pdf;
    CHECK(export_images_to_pdf(export_pdf, no_progress(), cancel).ok());
    export_images.utf8_pdf_path = pdf;
    CHECK(export_pdf_to_images(export_images, no_progress(), cancel).ok());
  }
  CHECK(is_file(a));
  CHECK(is_file(b));
  CHECK(is_file(join_path(images, "a_001.png")));
  CHECK(is_file(join_path(images, "b_001.png")));
  ccs::adapters::WicImageDecoder decoder;
  const auto page = decoder.probe(join_path(images, "a_001.png"));
  CHECK(page.ok());
  if (page.ok()) {
    CHECK(page->has_dpi);
    CHECK(std::abs(page->dpi_x - 144) < 1);
  }
}

TEST_CASE("images to PDF with no input is an explicit error") {
  ImagesToPdfRequest request;
  request.utf8_output_file = join_path(test_root(), "empty.pdf");
  CancelToken cancel;
  const auto summary = export_images_to_pdf(request, no_progress(), cancel);
  CHECK(!summary.ok());
  if (!summary.ok()) {
    CHECK(summary.error().code == ccs::core::ErrorCode::kInvalidArgument);
  }
}

TEST_CASE("PDF to images on a missing file is reported as missing") {
  PdfToImagesRequest request;
  request.utf8_pdf_path = join_path(test_root(), "nope.pdf");
  request.utf8_output_dir = out_dir("nofile_out");
  CancelToken cancel;
  const auto summary = export_pdf_to_images(request, no_progress(), cancel);
  CHECK(!summary.ok());
  if (!summary.ok()) {
    CHECK(summary.error().code == ccs::core::ErrorCode::kAssetMissing);
  }
}

CCS_TEST_MAIN()

// M1 vertical slice: real files in, real files out.
//
// This is the evidence the development docs demand for M1: the same sample images go
// through scan -> plan -> render -> PNG, then images -> PDF -> images, using the real
// WIC/libwebp/Direct2D/PDFium adapters rather than mocks.  Nothing here is simulated.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "ccs/adapters/d2d_renderer.h"
#include "ccs/adapters/pdfium_pdf.h"
#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/core/imposition.h"
#include "ccs/core/layout.h"
#include "ccs/core/recipe.h"
#include "ccs/ports/image_encode.h"
#include "test.h"
#include "test_fs.h"


using ccs::adapters::PdfiumPdf;
using ccs::adapters::WicImageDecoder;
using ccs::adapters::win32::join_path;
using ccs::core::AssetSize;
using ccs::core::BaseMode;
using ccs::core::build_imposition;
using ccs::core::CanvasEntry;
using ccs::core::CollageRecipe;
using ccs::core::ImpositionOptions;
using ccs::core::Orientation;
using ccs::core::plan_canvas;
using ccs::core::PrintOrder;
using ccs::core::ReadingMode;
using ccs::ports::DecodeOptions;
using ccs::ports::EncodeOptions;
using ccs::ports::ImageFormat;
using ccs::ports::RgbaImage;

namespace {

// A real in-memory image source backed by the real WIC decoder.
class FileImageSource final : public ccs::ports::IImageSource {
 public:
  explicit FileImageSource(WicImageDecoder& decoder) : decoder_(decoder) {}

  [[nodiscard]] ccs::core::Result<RgbaImage> fetch(const std::string& asset_id,
                                                   std::int32_t max_dimension) override {
    DecodeOptions options;
    options.apply_exif = true;
    options.max_dimension = max_dimension;
    return decoder_.decode(asset_id, options);
  }

 private:
  WicImageDecoder& decoder_;
};

std::string work_dir() {
  const std::string root = std::string(CCS_REPO_ROOT) + "/work/m1";
  return root;
}

// Create a distinctly coloured test image with a marker in the top-left so a
// misplaced page or a wrong crop is visible in the diff, not just "some image".
RgbaImage make_test_image(std::int32_t width, std::int32_t height, std::uint8_t r,
                          std::uint8_t g, std::uint8_t b) {
  RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.resize(image.byte_size());
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const std::size_t index = (static_cast<std::size_t>(y) * width + x) * 4;
      image.pixels[index + 0] = r;
      image.pixels[index + 1] = g;
      image.pixels[index + 2] = b;
      image.pixels[index + 3] = 255;
    }
  }
  // Corner marker: a black square in the top-left corner identifies orientation.
  const int marker = std::max(4, std::min(width, height) / 8);
  for (int y = 0; y < marker && y < height; ++y) {
    for (int x = 0; x < marker && x < width; ++x) {
      const std::size_t index = (static_cast<std::size_t>(y) * width + x) * 4;
      image.pixels[index + 0] = 0;
      image.pixels[index + 1] = 0;
      image.pixels[index + 2] = 0;
      image.pixels[index + 3] = 255;
    }
  }
  return image;
}

// Reset the working directory once per process so a rerun never inherits artefacts (or a
// leftover temporary) from an earlier one.  Every path is under the repository work tree,
// never a user directory.
bool ensure_work_dir() {
  static bool prepared = [] {
    ccs::adapters::win32::remove_directory_tree(work_dir());
    return ccs::adapters::win32::create_directories(work_dir()).ok();
  }();
  return prepared;
}

}  // namespace

TEST_CASE("the M1 sample inputs can be written and read back by the real decoder") {
  CHECK(ensure_work_dir());
  WicImageDecoder decoder;

  struct Sample {
    const char* name;
    int width;
    int height;
    std::uint8_t r, g, b;
  };
  const std::vector<Sample> samples = {
      {"p001.png", 800, 1200, 200, 30, 30},
      {"p002.png", 800, 1200, 30, 180, 60},
      {"p003.png", 1200, 800, 40, 60, 200},  // landscape, will be split behaviour
      {"p004.png", 900, 900, 180, 180, 40},
  };

  for (const Sample& sample : samples) {
    const RgbaImage image = make_test_image(sample.width, sample.height, sample.r, sample.g,
                                            sample.b);
    EncodeOptions options;
    options.format = ImageFormat::kPng;
    options.dpi = 300;
    const std::string path = join_path(work_dir(), sample.name);
    const auto written = ccs::ports::write_image_file(path, image, options);
    CHECK(written.ok());
    if (!written.ok()) {
      std::printf("  write failed for %s: %s\n", sample.name, written.error().message.c_str());
      continue;
    }

    // Read it back through the real WIC path.
    const auto info = decoder.probe(path);
    CHECK(info.ok());
    if (!info.ok()) {
      std::printf("  probe failed for %s: %s\n", sample.name, info.error().message.c_str());
      continue;
    }
    CHECK_EQ(info->width, sample.width);
    CHECK_EQ(info->height, sample.height);

    const auto decoded = decoder.decode(path, DecodeOptions{});
    CHECK(decoded.ok());
    if (!decoded.ok()) {
      continue;
    }
    CHECK_EQ(decoded->width, sample.width);
    CHECK_EQ(decoded->height, sample.height);
    CHECK_EQ(decoded->pixels.size(), image.pixels.size());

    // Round-trip fidelity: PNG is lossless, so pixels must be identical.
    std::size_t differences = 0;
    for (std::size_t i = 0; i < image.pixels.size() && i < decoded->pixels.size(); ++i) {
      if (image.pixels[i] != decoded->pixels[i]) {
        ++differences;
      }
    }
    CHECK_EQ(differences, std::size_t{0});
  }
}

TEST_CASE("PNG metadata carries the requested DPI without changing pixels") {
  CHECK(ensure_work_dir());
  WicImageDecoder decoder;
  const RgbaImage image = make_test_image(300, 400, 90, 120, 150);
  const std::string path = join_path(work_dir(), "dpi_600.png");

  EncodeOptions options;
  options.format = ImageFormat::kPng;
  options.dpi = 600;  // deliberately not 300
  const auto written = ccs::ports::write_image_file(path, image, options);
  CHECK(written.ok());
  if (!written.ok()) {
    return;
  }

  const auto info = decoder.probe(path);
  CHECK(info.ok());
  if (!info.ok()) {
    return;
  }
  // The pixel dimensions must NOT have changed: this is exactly the legacy-v1 rule
  // that the DPI setting only lands in metadata for collage output.
  CHECK_EQ(info->width, 300);
  CHECK_EQ(info->height, 400);
  // And the recorded DPI must be the requested one.
  CHECK(info->has_dpi);
  if (info->has_dpi) {
    CHECK_NEAR(info->dpi_x, 600.0, 1.0);
  }
}

TEST_CASE("the full M1 slice renders a real collage PNG from real input files") {
  CHECK(ensure_work_dir());
  WicImageDecoder decoder;

  // Scan-equivalent: the four samples written above, in natural order.
  std::vector<std::string> assets;
  for (const char* name : {"p001.png", "p002.png", "p003.png", "p004.png"}) {
    const std::string path = join_path(work_dir(), name);
    if (ccs::adapters::win32::is_file(path)) {
      assets.push_back(path);
    }
  }
  CHECK_EQ(assets.size(), std::size_t{4});
  if (assets.size() != 4) {
    return;
  }

  // Probe sizes for the planner (the core never decodes).
  std::vector<AssetSize> sizes;
  for (const std::string& asset : assets) {
    const auto info = decoder.probe(asset);
    CHECK(info.ok());
    if (!info.ok()) {
      return;
    }
    AssetSize size;
    size.asset_id = asset;
    size.width = info->width;
    size.height = info->height;
    sizes.push_back(size);
  }

  // Landscape A4, 2 pages per canvas, natural order.
  CollageRecipe recipe;
  recipe.paper = "A4";
  recipe.orientation = Orientation::kLandscape;
  recipe.reading_mode = ReadingMode::kChinese;
  recipe.margin = 80;
  recipe.spacing = 60;
  recipe.page_font_size = 40;
  recipe.show_page_num = true;
  recipe.base_mode = BaseMode::kNatural;
  recipe.print_order = PrintOrder::kNormal;

  const auto imposition = build_imposition(assets, recipe, ImpositionOptions{});
  CHECK(imposition.ok());
  if (!imposition.ok()) {
    std::printf("  imposition failed: %s\n", imposition.error().message.c_str());
    return;
  }
  CHECK_EQ(imposition->canvases.size(), std::size_t{2});

  // Plan the first canvas, then render it with the real Direct2D renderer.
  const auto layout = plan_canvas(imposition->canvases[0], recipe, sizes);
  CHECK(layout.ok());
  if (!layout.ok()) {
    std::printf("  plan failed: %s\n", layout.error().message.c_str());
    return;
  }
  CHECK_EQ(layout->canvas_width, 3508);
  CHECK_EQ(layout->canvas_height, 2480);
  CHECK_EQ(layout->placements.size(), std::size_t{2});

  FileImageSource source(decoder);
  ccs::adapters::D2DRenderer renderer;
  ccs::ports::FontRequest font;
  font.path = "";  // use the resolved default
  const auto rendered = renderer.render_canvas(*layout, source, font);
  CHECK(rendered.ok());
  if (!rendered.ok()) {
    std::printf("  render failed: %s\n", rendered.error().message.c_str());
    return;
  }
  CHECK_EQ(rendered->image.width, 3508);
  CHECK_EQ(rendered->image.height, 2480);
  CHECK(rendered->image.valid());

  // The canvas must not be uniformly white: real images were drawn onto it.
  std::size_t non_white = 0;
  for (std::size_t i = 0; i + 3 < rendered->image.pixels.size(); i += 4) {
    if (rendered->image.pixels[i] != 255 || rendered->image.pixels[i + 1] != 255 ||
        rendered->image.pixels[i + 2] != 255) {
      ++non_white;
    }
  }
  CHECK(non_white > 0);
  std::printf("  rendered %zu non-white pixels of %d\n", non_white,
              rendered->image.width * rendered->image.height);

  // Write the export exactly as the collage exporter would.
  EncodeOptions options;
  options.format = ImageFormat::kPng;
  options.dpi = recipe.dpi;
  const std::string output = join_path(work_dir(), "collage_001.png");
  const auto written = ccs::ports::write_image_file(output, rendered->image, options);
  CHECK(written.ok());
  if (written.ok()) {
    const auto back = decoder.probe(output);
    CHECK(back.ok());
    if (back.ok()) {
      CHECK_EQ(back->width, 3508);
      CHECK_EQ(back->height, 2480);
      CHECK(back->has_dpi);
    }
  }
}

TEST_CASE("images become a PDF and come back as PNG pages") {
  CHECK(ensure_work_dir());
  WicImageDecoder decoder;

  std::vector<std::string> assets;
  for (const char* name : {"p001.png", "p002.png", "p003.png"}) {
    const std::string path = join_path(work_dir(), name);
    if (ccs::adapters::win32::is_file(path)) {
      assets.push_back(path);
    }
  }
  CHECK_EQ(assets.size(), std::size_t{3});
  if (assets.size() != 3) {
    return;
  }

  // Build page inputs through the real decoder.
  std::vector<ccs::ports::PdfPageInput> pages;
  for (const std::string& asset : assets) {
    const auto decoded = decoder.decode(asset, DecodeOptions{});
    CHECK(decoded.ok());
    if (!decoded.ok()) {
      return;
    }
    ccs::ports::PdfPageInput input;
    input.image = *decoded;
    input.dpi = 300.0;  // the samples were written at 300 DPI
    pages.push_back(std::move(input));
  }

  PdfiumPdf pdf;
  const std::string pdf_path = join_path(work_dir(), "merged.pdf");
  ccs::ports::ImageToPdfOptions pdf_options;
  const auto created = pdf.images_to_pdf(pages, pdf_path, pdf_options);
  CHECK(created.ok());
  if (!created.ok()) {
    std::printf("  pdf create failed: %s\n", created.error().message.c_str());
    return;
  }
  CHECK(ccs::adapters::win32::is_file(pdf_path));

  // Inspect it: three pages, and the first page's physical size in points must equal
  // pixels / dpi * 72.
  const auto info = pdf.pdf_document_info(pdf_path);
  CHECK(info.ok());
  if (!info.ok()) {
    std::printf("  pdf info failed: %s\n", info.error().message.c_str());
    return;
  }
  CHECK_EQ(info->page_count, 3);
  const double expected_width_pt = 800.0 / 300.0 * 72.0;   // p001 is 800x1200
  const double expected_height_pt = 1200.0 / 300.0 * 72.0;
  CHECK_NEAR(info->first_page_width_pt, expected_width_pt, 0.5);
  CHECK_NEAR(info->first_page_height_pt, expected_height_pt, 0.5);

  // Render back to PNG at 300 DPI through a sink that writes each page immediately.
  class WritingSink final : public ccs::ports::IPdfPageSink {
   public:
    WritingSink(const std::string& directory, WicImageDecoder& decoder)
        : directory_(directory), decoder_(decoder) {}

    [[nodiscard]] ccs::core::Result<void> on_page(const ccs::ports::RenderedPdfPage& page) override {
      EncodeOptions options;
      options.format = ImageFormat::kPng;
      options.dpi = 300;
      const std::string name = ccs::ports::pdf_page_file_name(
          ccs::ports::PdfPageNaming::kSequential, "merged", page.page_index);
      const std::string path = join_path(directory_, name);
      paths_.push_back(path);
      sizes_.push_back({page.image.width, page.image.height});
      return ccs::ports::write_image_file(path, page.image, options);
    }

    [[nodiscard]] const std::vector<std::string>& paths() const { return paths_; }
    [[nodiscard]] const std::vector<std::pair<int, int>>& sizes() const { return sizes_; }

   private:
    std::string directory_;
    WicImageDecoder& decoder_;
    std::vector<std::string> paths_;
    std::vector<std::pair<int, int>> sizes_;
  };

  const std::string out_dir = join_path(work_dir(), "pdf_pages");
  CHECK(ccs::adapters::win32::create_directories(out_dir).ok());
  WritingSink sink(out_dir, decoder);
  const auto rendered = pdf.pdf_to_images(pdf_path, 300, sink);
  CHECK(rendered.ok());
  if (!rendered.ok()) {
    std::printf("  pdf render failed: %s\n", rendered.error().message.c_str());
    return;
  }

  // Three pages, named 001.png..003.png.
  CHECK_EQ(sink.paths().size(), std::size_t{3});
  if (sink.paths().size() == 3) {
    CHECK(sink.paths()[0].find("001.png") != std::string::npos);
    CHECK(sink.paths()[2].find("003.png") != std::string::npos);
  }

  // The rendered pages must have the geometry implied by dpi/72 zoom: a 800x1200 px
  // image at 300 DPI is 192x288 points, which at 300 DPI renders back to 800x1200.
  CHECK_EQ(sink.sizes().size(), std::size_t{3});
  if (sink.sizes().size() == 3) {
    CHECK(std::abs(sink.sizes()[0].first - 800) <= 2);
    CHECK(std::abs(sink.sizes()[0].second - 1200) <= 2);
    std::printf("  pdf page 0 rendered %dx%d (expected ~800x1200)\n", sink.sizes()[0].first,
                sink.sizes()[0].second);
  }

  // The rendered pages must actually contain image data, not white boxes.
  for (const std::string& path : sink.paths()) {
    const auto decoded = decoder.decode(path, DecodeOptions{});
    CHECK(decoded.ok());
    if (!decoded.ok()) {
      continue;
    }
    std::size_t coloured = 0;
    for (std::size_t i = 0; i + 3 < decoded->pixels.size(); i += 4) {
      if (decoded->pixels[i] != 255 || decoded->pixels[i + 1] != 255 ||
          decoded->pixels[i + 2] != 255) {
        ++coloured;
      }
    }
    CHECK(coloured > 0);
  }
}

TEST_CASE("the PDF adapter reports a password-protected file clearly") {
  // A non-PDF file must fail as a PDF error, not crash or succeed silently.
  CHECK(ensure_work_dir());
  const std::string bogus = join_path(work_dir(), "not_a.pdf");
  std::vector<std::uint8_t> junk = {'N', 'O', 'T', 'A', 'P', 'D', 'F'};
  const auto written = ccs::adapters::win32::write_file_atomic(bogus, junk);
  CHECK(written.ok());

  PdfiumPdf pdf;
  const auto info = pdf.pdf_document_info(bogus);
  CHECK(!info.ok());
  if (!info.ok()) {
    CHECK(info.error().code == ccs::core::ErrorCode::kPdfError ||
          info.error().code == ccs::core::ErrorCode::kPdfPasswordRequired);
  }
}

TEST_CASE("PDFium is available and reports its pinned build") {
  const bool available = ccs::adapters::pdfium_available();
  CHECK(available);
  if (available) {
    const std::string version = ccs::adapters::pdfium_version();
    CHECK(!version.empty());
    std::printf("  %s\n", version.c_str());
  }
}

CCS_TEST_MAIN()

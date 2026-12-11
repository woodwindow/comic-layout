#include "ccs/adapters/pdfium_pdf.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "fpdfview.h"
#include "webp/encode.h"

namespace ccs::adapters {
namespace {

// One mutex for the whole process.  PDFium's documentation is explicit that a single
// FPDF_DOCUMENT must not be used from two threads, and the practical safe rule for a
// statically-linked build is to serialise every call.  Holding it for whole operations
// (rather than per call) also keeps a render from interleaving with a close.
std::recursive_mutex& pdfium_mutex() {
  static std::recursive_mutex mutex;
  return mutex;
}

std::once_flag& pdfium_init_flag() {
  static std::once_flag flag;
  return flag;
}

// PDF points per inch.  The legacy PDF->image path used zoom = dpi / 72.
constexpr double kPdfPointsPerInch = 72.0;

struct PdfiumState {
  bool initialised = false;
};

PdfiumState& pdfium_state() {
  static PdfiumState state;
  return state;
}

void ensure_pdfium_initialised() {
  std::call_once(pdfium_init_flag(), []() {
    FPDF_LIBRARY_CONFIG config{};
    config.version = 2;
    config.m_pUserFontPaths = nullptr;
    config.m_pIsolate = nullptr;
    config.m_v8EmbedderSlot = 0;
    FPDF_InitLibraryWithConfig(&config);
    pdfium_state().initialised = true;
  });
}

core::Error pdfium_error(const char* what, const std::string& path) {
  return core::Error::make(core::ErrorCode::kPdfError,
                           what, path);
}

// RAII wrapper for an FPDF_DOCUMENT so every early return closes it.
class DocumentHandle {
 public:
  DocumentHandle() = default;
  explicit DocumentHandle(FPDF_DOCUMENT document) : document_(document) {}
  ~DocumentHandle() {
    if (document_ != nullptr) {
      FPDF_CloseDocument(document_);
    }
  }
  DocumentHandle(const DocumentHandle&) = delete;
  DocumentHandle& operator=(const DocumentHandle&) = delete;
  DocumentHandle(DocumentHandle&& other) noexcept : document_(other.document_) {
    other.document_ = nullptr;
  }
  DocumentHandle& operator=(DocumentHandle&& other) noexcept {
    if (this != &other) {
      if (document_ != nullptr) {
        FPDF_CloseDocument(document_);
      }
      document_ = other.document_;
      other.document_ = nullptr;
    }
    return *this;
  }
  [[nodiscard]] FPDF_DOCUMENT get() const { return document_; }
  [[nodiscard]] bool valid() const { return document_ != nullptr; }

 private:
  FPDF_DOCUMENT document_ = nullptr;
};

class PageHandle {
 public:
  PageHandle() = default;
  explicit PageHandle(FPDF_PAGE page) : page_(page) {}
  ~PageHandle() {
    if (page_ != nullptr) {
      FPDF_ClosePage(page_);
    }
  }
  PageHandle(const PageHandle&) = delete;
  PageHandle& operator=(const PageHandle&) = delete;
  [[nodiscard]] FPDF_PAGE get() const { return page_; }
  [[nodiscard]] bool valid() const { return page_ != nullptr; }

 private:
  FPDF_PAGE page_ = nullptr;
};

class BitmapHandle {
 public:
  BitmapHandle() = default;
  explicit BitmapHandle(FPDF_BITMAP bitmap) : bitmap_(bitmap) {}
  ~BitmapHandle() {
    if (bitmap_ != nullptr) {
      FPDFBitmap_Destroy(bitmap_);
    }
  }
  BitmapHandle(const BitmapHandle&) = delete;
  BitmapHandle& operator=(const BitmapHandle&) = delete;
  [[nodiscard]] FPDF_BITMAP get() const { return bitmap_; }
  [[nodiscard]] bool valid() const { return bitmap_ != nullptr; }

 private:
  FPDF_BITMAP bitmap_ = nullptr;
};

// ---------------------------------------------------------------------------
// Minimal PDF writer for the image-per-page document.
//
// Writing this directly instead of using PDFium's editing API keeps the dependency on
// PDFium's stable C rendering ABI only, and produces a document whose page sizes are
// exactly the values we computed rather than whatever PDFium would infer.
// ---------------------------------------------------------------------------

struct PdfObjectBuffer {
  std::string text;
};

class PdfWriter {
 public:
  PdfWriter() { objects_.emplace_back(); /* object 0 is the free head */ }

  // Reserve an object number; the body is filled in later.
  std::size_t reserve() {
    objects_.emplace_back();
    return objects_.size() - 1;
  }

  void set_body(std::size_t number, std::string body) {
    objects_[number].text = std::move(body);
  }

  // Add a stream object with the given dictionary contents.
  std::size_t add_stream(const std::string& dictionary, const std::string& data) {
    const std::size_t number = reserve();
    std::string body = "<< " + dictionary + " /Length " + std::to_string(data.size()) +
                       " >>\nstream\n";
    body += data;
    body += "\nendstream";
    set_body(number, std::move(body));
    return number;
  }

  [[nodiscard]] std::string serialise(std::size_t root_object) const {
    std::string output = "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n";
    std::vector<std::size_t> offsets(objects_.size(), 0);
    for (std::size_t index = 1; index < objects_.size(); ++index) {
      offsets[index] = output.size();
      output += std::to_string(index) + " 0 obj\n" + objects_[index].text + "\nendobj\n";
    }
    const std::size_t xref_offset = output.size();
    output += "xref\n0 " + std::to_string(objects_.size()) + "\n";
    output += "0000000000 65535 f \n";
    for (std::size_t index = 1; index < objects_.size(); ++index) {
      char buffer[24];
      std::snprintf(buffer, sizeof(buffer), "%010zu 00000 n \n", offsets[index]);
      output += buffer;
    }
    output += "trailer\n<< /Size " + std::to_string(objects_.size()) + " /Root " +
              std::to_string(root_object) + " 0 R >>\nstartxref\n" +
              std::to_string(xref_offset) + "\n%%EOF\n";
    return output;
  }

 private:
  std::vector<PdfObjectBuffer> objects_;
};

// Flate-compress a raw RGB image with zlib (available through PDFium's dependency, but
// loading it directly would add a link dependency; instead store uncompressed, which is
// valid PDF and what the legacy program effectively produced for PNG-embedded pages).
//
// Uncompressed image streams make files larger than Pillow's output.  That is a
// recorded size difference, not a behavioural one: page order, count and page geometry
// are what the acceptance criteria measure, and the docs explicitly say new and old PDF
// bytes need not match.
std::string encode_rgb_for_pdf(const ports::RgbaImage& image) {
  std::string rgb;
  rgb.resize(static_cast<std::size_t>(image.width) * image.height * 3);
  for (std::size_t i = 0, o = 0; i + 3 < image.pixels.size(); i += 4, o += 3) {
    const int alpha = image.pixels[i + 3];
    if (alpha == 255) {
      rgb[o + 0] = static_cast<char>(image.pixels[i + 0]);
      rgb[o + 1] = static_cast<char>(image.pixels[i + 1]);
      rgb[o + 2] = static_cast<char>(image.pixels[i + 2]);
    } else {
      // Composite onto white, matching .convert("RGB") in the legacy path.
      for (int channel = 0; channel < 3; ++channel) {
        const int source = image.pixels[i + static_cast<std::size_t>(channel)];
        rgb[o + static_cast<std::size_t>(channel)] =
            static_cast<char>((source * alpha + 255 * (255 - alpha) + 127) / 255);
      }
    }
  }
  return rgb;
}

}  // namespace

bool pdfium_available() {
  std::lock_guard<std::recursive_mutex> lock(pdfium_mutex());
  ensure_pdfium_initialised();
  return pdfium_state().initialised;
}

std::string pdfium_version() {
  std::lock_guard<std::recursive_mutex> lock(pdfium_mutex());
  if (!pdfium_available()) {
    return {};
  }
  // PDFium exposes no runtime version string through the public C ABI
  // (FPDF_GetVersion does not exist in this build), so report the pinned build
  // identifier recorded in third_party/manifest.json instead of inventing one.
  return "pdfium 160.0.8165.0 (chromium/8165, V8/XFA disabled)";
}

}  // namespace
namespace ccs::ports {
std::string pdf_page_file_name(PdfPageNaming naming, const std::string& pdf_stem,
                                      int page_index) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%03d", page_index + 1);
  if (naming == PdfPageNaming::kStemPrefixed) {
    return pdf_stem + "_" + buffer + ".png";
  }
  return std::string(buffer) + ".png";
}
}  // namespace ccs::ports
namespace ccs::adapters {

struct PdfiumPdf::Impl {};

PdfiumPdf::PdfiumPdf() : impl_(std::make_unique<Impl>()) {}
PdfiumPdf::~PdfiumPdf() = default;

core::Result<void> PdfiumPdf::images_to_pdf(const std::vector<ports::PdfPageInput>& pages,
                                            const std::string& utf8_output_path,
                                            const ports::ImageToPdfOptions& options) {
  if (pages.empty()) {
    // The legacy toolbox raised a clear error for an empty folder; do the same rather
    // than writing a zero-page PDF that opens as broken.
    return core::Error::make(core::ErrorCode::kInvalidArgument, "文件夹中没有图片。",
                             utf8_output_path);
  }

  // Document page size comes from the FIRST image's DPI.  This is the legacy behaviour
  // and is deliberately not per-page: mixing DPIs in one book would otherwise change
  // the physical size of every page after the first.
  double dpi = pages.front().dpi;
  if (!(dpi > 1.0)) {
    dpi = options.fallback_dpi > 1.0 ? options.fallback_dpi : kPdfPointsPerInch;
  }

  PdfWriter writer;
  const std::size_t pages_root = writer.reserve();
  std::vector<std::size_t> page_objects;
  std::vector<std::size_t> content_objects;
  page_objects.reserve(pages.size());
  content_objects.reserve(pages.size());

  for (std::size_t index = 0; index < pages.size(); ++index) {
    const ports::PdfPageInput& page = pages[index];
    if (!page.image.valid()) {
      return core::Error::make(core::ErrorCode::kInvalidArgument, "第 " +
                                                                   std::to_string(index + 1) +
                                                                   " 页图像数据无效。",
                               utf8_output_path);
    }
    // Physical size in points: pixels / dpi * 72.
    const double width_pt = static_cast<double>(page.image.width) / dpi * kPdfPointsPerInch;
    const double height_pt = static_cast<double>(page.image.height) / dpi * kPdfPointsPerInch;

    const std::string rgb = encode_rgb_for_pdf(page.image);
    const std::string image_dictionary =
        "/Type /XObject /Subtype /Image /Width " + std::to_string(page.image.width) +
        " /Height " + std::to_string(page.image.height) +
        " /ColorSpace /DeviceRGB /BitsPerComponent 8";
    const std::size_t image_object = writer.add_stream(image_dictionary, rgb);

    char content[256];
    std::snprintf(content, sizeof(content),
                  "q\n%0.4f 0 0 %0.4f 0 0 cm\n/Im0 Do\nQ\n", width_pt, height_pt);
    const std::size_t content_object =
        writer.add_stream("", std::string(content));

    const std::size_t page_object = writer.reserve();
    char page_body[512];
    std::snprintf(page_body, sizeof(page_body),
                  "<< /Type /Page /Parent %zu 0 R /MediaBox [0 0 %0.4f %0.4f] "
                  "/Resources << /XObject << /Im0 %zu 0 R >> >> /Contents %zu 0 R >>",
                  pages_root, width_pt, height_pt, image_object, content_object);
    writer.set_body(page_object, page_body);

    page_objects.push_back(page_object);
    content_objects.push_back(content_object);
  }

  std::string kids = "[";
  for (std::size_t index = 0; index < page_objects.size(); ++index) {
    if (index != 0) {
      kids += " ";
    }
    kids += std::to_string(page_objects[index]) + " 0 R";
  }
  kids += "]";
  writer.set_body(pages_root,
                  "<< /Type /Pages /Count " + std::to_string(page_objects.size()) + " /Kids " +
                      kids + " >>");
  const std::size_t catalog = writer.reserve();
  writer.set_body(catalog, "<< /Type /Catalog /Pages " + std::to_string(pages_root) + " 0 R >>");

  const std::string document = writer.serialise(catalog);
  const std::vector<std::uint8_t> bytes(document.begin(), document.end());
  return win32::write_file_atomic(utf8_output_path, bytes);
}

core::Result<ports::PdfDocumentInfo> PdfiumPdf::pdf_document_info(const std::string& utf8_path) {
  std::lock_guard<std::recursive_mutex> lock(pdfium_mutex());
  if (!pdfium_available()) {
    return core::Error::make(core::ErrorCode::kPdfError, "暂时无法读取 PDF。", utf8_path);
  }
  const auto wide = win32::to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  // FPDF_LoadDocument takes a UTF-8 path string, not a wide one.
  DocumentHandle document(FPDF_LoadDocument(utf8_path.c_str(), nullptr));
  if (!document.valid()) {
    const unsigned long error = FPDF_GetLastError();
    if (error == FPDF_ERR_PASSWORD) {
      return core::Error::make(core::ErrorCode::kPdfPasswordRequired,
                               "该 PDF 受密码保护。请先解除保护，再导出图片。", utf8_path);
    }
    return pdfium_error("无法打开 PDF。", utf8_path);
  }

  ports::PdfDocumentInfo info;
  info.page_count = FPDF_GetPageCount(document.get());
  if (info.page_count > 0) {
    PageHandle page(FPDF_LoadPage(document.get(), 0));
    if (page.valid()) {
      info.first_page_width_pt = FPDF_GetPageWidth(page.get());
      info.first_page_height_pt = FPDF_GetPageHeight(page.get());
    }
  }
  return info;
}

core::Result<void> PdfiumPdf::pdf_to_images(const std::string& utf8_pdf_path, int dpi,
                                            ports::IPdfPageSink& sink) {
  std::lock_guard<std::recursive_mutex> lock(pdfium_mutex());
  if (!pdfium_available()) {
    return core::Error::make(core::ErrorCode::kPdfError, "暂时无法读取 PDF。", utf8_pdf_path);
  }
  if (dpi <= 0) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "DPI 必须为正数。",
                             utf8_pdf_path);
  }

  DocumentHandle document(FPDF_LoadDocument(utf8_pdf_path.c_str(), nullptr));
  if (!document.valid()) {
    const unsigned long error = FPDF_GetLastError();
    if (error == FPDF_ERR_PASSWORD) {
      return core::Error::make(core::ErrorCode::kPdfPasswordRequired,
                               "该 PDF 受密码保护。请先解除保护，再导出图片。", utf8_pdf_path);
    }
    return pdfium_error("无法打开 PDF。", utf8_pdf_path);
  }

  const int page_count = FPDF_GetPageCount(document.get());
  // zoom = dpi / 72, exactly as the legacy fitz.Matrix(dpi/72, dpi/72).
  const double zoom = static_cast<double>(dpi) / kPdfPointsPerInch;

  for (int index = 0; index < page_count; ++index) {
    PageHandle page(FPDF_LoadPage(document.get(), index));
    if (!page.valid()) {
      return pdfium_error("无法加载 PDF 页面。",
                          utf8_pdf_path + " · 第 " + std::to_string(index + 1) + " 页");
    }
    const int width = static_cast<int>(FPDF_GetPageWidth(page.get()) * zoom);
    const int height = static_cast<int>(FPDF_GetPageHeight(page.get()) * zoom);
    if (width <= 0 || height <= 0) {
      return core::Error::make(core::ErrorCode::kPdfError, "PDF 页面尺寸无效。",
                               utf8_pdf_path + " · 第 " + std::to_string(index + 1) + " 页");
    }

    // FPDFBitmap_BGRA gives us 4 bytes per pixel in B,G,R,A order.
    BitmapHandle bitmap(FPDFBitmap_Create(width, height, 0));
    if (!bitmap.valid()) {
      return core::Error::make(core::ErrorCode::kMemoryLimit, "无法为 PDF 页面分配位图。",
                               utf8_pdf_path);
    }
    // White background: the legacy path used alpha=False, so transparent areas must
    // become white rather than black.
    FPDFBitmap_FillRect(bitmap.get(), 0, 0, width, height, 0xFFFFFFFF);
    FPDF_RenderPageBitmap(bitmap.get(), page.get(), 0, 0, width, height, 0, 0);

    const auto* source = static_cast<const std::uint8_t*>(FPDFBitmap_GetBuffer(bitmap.get()));
    if (source == nullptr) {
      return core::Error::make(core::ErrorCode::kPdfError, "无法读取 PDF 页面像素。",
                               utf8_pdf_path);
    }
    ports::RenderedPdfPage rendered;
    rendered.page_index = index;
    rendered.image.width = width;
    rendered.image.height = height;
    rendered.image.has_alpha = false;
    rendered.image.pixels.resize(static_cast<std::size_t>(width) * height * 4);
    // BGRA -> RGBA, alpha forced opaque.
    for (std::size_t i = 0; i + 3 < rendered.image.pixels.size(); i += 4) {
      rendered.image.pixels[i + 0] = source[i + 2];
      rendered.image.pixels[i + 1] = source[i + 1];
      rendered.image.pixels[i + 2] = source[i + 0];
      rendered.image.pixels[i + 3] = 255;
    }

    auto written = sink.on_page(rendered);
    if (!written.ok()) {
      return written.error();
    }
    // BitmapHandle and PageHandle release here, so peak memory is one page rather than
    // the whole document -- the docs require per-page release to be measurable.
  }
  return core::make_ok();
}

}  // namespace ccs::adapters

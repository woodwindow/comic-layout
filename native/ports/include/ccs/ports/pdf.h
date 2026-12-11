// PDF port.
//
// Two operations, both from the legacy program:
//   * images -> PDF: one page per image, the page size taken from the FIRST image's
//     DPI (legacy behaviour, deliberately not per-page);
//   * PDF -> PNG pages at a chosen DPI (zoom = dpi / 72).
//
// PDFium is not thread safe for document handles, so the port's contract states that
// every call is serialised by the implementation.
#ifndef CCS_PORTS_PDF_H_
#define CCS_PORTS_PDF_H_

#include <cstdint>
#include <string>
#include <vector>

#include "ccs/core/result.h"
#include "ccs/ports/image_decode.h"

namespace ccs::ports {

// One page image to embed.
struct PdfPageInput {
  RgbaImage image;
  // The DPI the image should be interpreted at.  Only the first page's DPI is used
  // for the document-level size, matching the legacy program; the rest are recorded
  // but do not change page geometry.
  double dpi = 72.0;
};

struct ImageToPdfOptions {
  // Fallback when the first image carries no usable DPI (legacy default: 72).
  double fallback_dpi = 72.0;
};

// Rendered page, already flattened to RGB (the legacy PDF->PNG path used
// alpha=False).
struct RenderedPdfPage {
  RgbaImage image;
  int page_index = 0;
};

struct PdfDocumentInfo {
  int page_count = 0;
  // Page size of the first page in points (1/72 inch).
  double first_page_width_pt = 0.0;
  double first_page_height_pt = 0.0;
};

// How to name the rendered files, matching the two legacy call sites.
enum class PdfPageNaming : std::uint8_t {
  // Toolbox: "001.png", "002.png", ...
  kSequential,
  // Batch pipeline: "<pdf stem>_001.png", ...
  kStemPrefixed,
};

// Render every page and hand each one to this sink so the caller can write and
// release it immediately.  Returning a vector of every page would defeat the docs'
// requirement to release per page and measure document-level growth.
class IPdfPageSink {
 public:
  virtual ~IPdfPageSink() = default;
  [[nodiscard]] virtual core::Result<void> on_page(const RenderedPdfPage& page) = 0;
};

// The PDF service interface.
class IPdfService {
 public:
  virtual ~IPdfService() = default;

  // One page per image.  The document page size comes from the FIRST image's DPI
  // (legacy behaviour, deliberately not per-page).
  [[nodiscard]] virtual core::Result<void> images_to_pdf(
      const std::vector<PdfPageInput>& pages, const std::string& utf8_output_path,
      const ImageToPdfOptions& options) = 0;

  [[nodiscard]] virtual core::Result<PdfDocumentInfo> pdf_document_info(
      const std::string& utf8_path) = 0;

  [[nodiscard]] virtual core::Result<void> pdf_to_images(const std::string& utf8_pdf_path,
                                                        int dpi, IPdfPageSink& sink) = 0;
};

// The file name a page would be written as, so the sink and the tests agree.
[[nodiscard]] std::string pdf_page_file_name(PdfPageNaming naming, const std::string& pdf_stem,
                                             int page_index);

}  // namespace ccs::ports

#endif  // CCS_PORTS_PDF_H_

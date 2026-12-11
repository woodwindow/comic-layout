// PDFium adapter.
//
// PDFium is NOT thread safe for document handles, and the development docs require
// every PDFium call in the process to be serialised — loading, rendering, editing,
// saving and closing.  That is enforced structurally here: a single process-wide
// recursive mutex is held for the whole of every public operation, so a caller cannot
// accidentally interleave two documents.
//
// Page images to PDF are written by hand (a minimal PDF writer) rather than through
// PDFium's document creation API, because PDFium's editing API is not part of the
// stable public ABI and the legacy program's output was a simple image-per-page
// document.  Rendering PDFs *to* images does go through PDFium.
#ifndef CCS_ADAPTERS_PDFIUM_PDF_H_
#define CCS_ADAPTERS_PDFIUM_PDF_H_

#include <memory>
#include <string>

#include "ccs/ports/pdf.h"

namespace ccs::adapters {

class PdfiumPdf final : public ports::IPdfService {
 public:
  PdfiumPdf();
  ~PdfiumPdf() override;

  PdfiumPdf(const PdfiumPdf&) = delete;
  PdfiumPdf& operator=(const PdfiumPdf&) = delete;

  [[nodiscard]] core::Result<void> images_to_pdf(const std::vector<ports::PdfPageInput>& pages,
                                                const std::string& utf8_output_path,
                                                const ports::ImageToPdfOptions& options) override;

  [[nodiscard]] core::Result<ports::PdfDocumentInfo> pdf_document_info(
      const std::string& utf8_path) override;

  [[nodiscard]] core::Result<void> pdf_to_images(const std::string& utf8_pdf_path, int dpi,
                                                 ports::IPdfPageSink& sink) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// True when pdfium.dll could be loaded and initialised.  The host uses this to show a
// native error instead of failing mid-export.
[[nodiscard]] bool pdfium_available();

// Version string reported by PDFium, for the dependency record.
[[nodiscard]] std::string pdfium_version();

}  // namespace ccs::adapters

#endif  // CCS_ADAPTERS_PDFIUM_PDF_H_

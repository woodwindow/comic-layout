// Image decoding through WIC, with libwebp for WebP.
//
// WIC covers PNG, JPEG, BMP and TIFF.  WebP is handled by libwebp rather than by a
// Store codec pack, because the legacy program accepted WebP everywhere and the
// system codec is not guaranteed on a clean Windows install.
//
// Colours are normalised to straight (non-premultiplied) 8-bit RGBA.  The legacy
// program did `opened.convert("RGB")` for collage pages and `convert("RGBA")` for
// cover regions, so both shapes are produced from one decode and the caller chooses
// how to composite.
#ifndef CCS_ADAPTERS_WIC_IMAGE_DECODER_H_
#define CCS_ADAPTERS_WIC_IMAGE_DECODER_H_

#include <memory>
#include <string>

#include "ccs/ports/image_decode.h"

namespace ccs::adapters {

class WicImageDecoder final : public ports::IImageDecoder {
 public:
  WicImageDecoder();
  ~WicImageDecoder() override;

  WicImageDecoder(const WicImageDecoder&) = delete;
  WicImageDecoder& operator=(const WicImageDecoder&) = delete;

  [[nodiscard]] core::Result<ports::ImageInfo> probe(const std::string& utf8_path) override;
  [[nodiscard]] core::Result<ports::RgbaImage> decode(const std::string& utf8_path,
                                                      const ports::DecodeOptions& options) override;
  [[nodiscard]] bool supports(const std::string& utf8_path) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Apply an EXIF orientation to upright pixels.  Exposed because the splitter needs
// the same transform and the tests exercise all eight cases directly.
[[nodiscard]] ports::RgbaImage apply_exif_orientation(const ports::RgbaImage& source,
                                                      ports::ExifOrientation orientation);

// True when the extension is one the legacy program accepted somewhere.  The
// per-workspace policy decides whether a given workspace scans it; this is only
// "can we decode it".
[[nodiscard]] bool is_decodable_extension(const std::string& utf8_path);

}  // namespace ccs::adapters

#endif  // CCS_ADAPTERS_WIC_IMAGE_DECODER_H_

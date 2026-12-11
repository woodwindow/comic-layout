// Image decoding port.
//
// The core never touches pixels, so everything that reads a file goes through this
// interface.  Adapters implement it; the application layer only sees this header.
#ifndef CCS_PORTS_IMAGE_DECODE_H_
#define CCS_PORTS_IMAGE_DECODE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ccs/core/result.h"

namespace ccs::ports {

// Straight (non-premultiplied) 8-bit RGBA, top-left origin, tightly packed.
// Alpha is meaningful only when `has_alpha` is true; otherwise every pixel is
// opaque and consumers may ignore the channel.
struct RgbaImage {
  std::int32_t width = 0;
  std::int32_t height = 0;
  bool has_alpha = false;
  std::vector<std::uint8_t> pixels;  // width * height * 4 bytes

  [[nodiscard]] std::size_t byte_size() const {
    return static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
  }
  [[nodiscard]] bool valid() const {
    return width > 0 && height > 0 && pixels.size() == byte_size();
  }
};

// EXIF orientation as stored by the camera.
enum class ExifOrientation : std::uint8_t {
  kNormal = 1,           // 1
  kFlipHorizontal = 2,   // 2
  kRotate180 = 3,        // 3
  kFlipVertical = 4,     // 4
  kTranspose = 5,        // 5
  kRotate90Cw = 6,       // 6
  kTransverse = 7,       // 7
  kRotate270Cw = 8,      // 8
};

// Metadata the layout stage needs before decoding full pixels.
struct ImageInfo {
  std::int32_t width = 0;   // EXIF-corrected width
  std::int32_t height = 0;  // EXIF-corrected height
  ExifOrientation orientation = ExifOrientation::kNormal;
  bool has_alpha = false;
  // DPI recorded in the file, if any.  Used by image->PDF, which takes the page
  // size from the first image only (legacy behaviour).
  bool has_dpi = false;
  double dpi_x = 0.0;
  double dpi_y = 0.0;
  // Format tag for diagnostics, e.g. "png", "jpeg", "webp".
  std::string format;
};

// Decoding options.
struct DecodeOptions {
  // Apply EXIF orientation so the returned pixels are upright.  The legacy splitter
  // and PDF paths both call ImageOps.exif_transpose, so this is normally true.
  bool apply_exif = true;
  // Decode at reduced resolution when the format supports it (JPEG, WebP).  Used
  // for thumbnails; 0 means full resolution.
  std::int32_t max_dimension = 0;
};

// Reads image metadata without decoding pixels where the format allows.
class IImageDecoder {
 public:
  virtual ~IImageDecoder() = default;

  // Probe width, height, orientation and DPI.  Must not decode full pixels: this is
  // called for every file in a scanned folder.
  [[nodiscard]] virtual core::Result<ImageInfo> probe(const std::string& utf8_path) = 0;

  // Decode to straight RGBA.
  [[nodiscard]] virtual core::Result<RgbaImage> decode(const std::string& utf8_path,
                                                      const DecodeOptions& options) = 0;

  // Cheap check used before probing, so an unsupported file is reported as
  // UNSUPPORTED_FORMAT rather than a generic failure.
  [[nodiscard]] virtual bool supports(const std::string& utf8_path) = 0;
};

}  // namespace ccs::ports

#endif  // CCS_PORTS_IMAGE_DECODE_H_

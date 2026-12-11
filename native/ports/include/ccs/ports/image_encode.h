// Image encoding port.
//
// The legacy program wrote PNG for every collage export (regardless of the `ext`
// setting, which the UI still displayed) and PNG for PDF page rendering.  JPEG is
// used by the cover exporter when the user picks a .jpg target.
#ifndef CCS_PORTS_IMAGE_ENCODE_H_
#define CCS_PORTS_IMAGE_ENCODE_H_

#include <cstdint>
#include <string>
#include <vector>

#include "ccs/core/result.h"
#include "ccs/ports/image_decode.h"

namespace ccs::ports {

enum class ImageFormat : std::uint8_t { kPng, kJpeg };

[[nodiscard]] const char* image_format_name(ImageFormat format) noexcept;
[[nodiscard]] ImageFormat image_format_from_extension(const std::string& path) noexcept;

struct EncodeOptions {
  ImageFormat format = ImageFormat::kPng;
  // Written into the file's metadata.  The legacy collage export recorded the
  // selected DPI here while keeping the fixed 300-DPI pixel dimensions; that is the
  // whole point of the DPI setting for collage output.
  std::int32_t dpi = 300;
  // JPEG only.  The legacy program used Pillow's default, which is 75 for JPEG but
  // it passed quality=100 for the PDF-embedded pages; covers used the default.
  int jpeg_quality = 100;
  // Flatten onto white before encoding (JPEG has no alpha).  The legacy cover
  // export did `bg = Image.new("RGB", size, "white"); bg.paste(image, mask=alpha)`.
  bool flatten_white = false;
};

// Encode RGBA pixels to a file.  Writes atomically through a temporary file in the
// same directory so a failure cannot leave a truncated output that looks valid.
[[nodiscard]] core::Result<void> write_image_file(const std::string& utf8_path,
                                                 const RgbaImage& image,
                                                 const EncodeOptions& options);

// Encode to an in-memory buffer (used for previews served through the resource
// bridge, and by tests).
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_image(const RgbaImage& image,
                                                                  const EncodeOptions& options);

}  // namespace ccs::ports

#endif  // CCS_PORTS_IMAGE_ENCODE_H_

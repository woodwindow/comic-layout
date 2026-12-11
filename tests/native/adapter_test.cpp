// Focused adapter tests, kept separate from the M1 slice so a crash in one adapter is
// easy to localise.
#include <cstdio>
#include <string>
#include <vector>

#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

using ccs::adapters::WicImageDecoder;
using ccs::adapters::win32::join_path;
using ccs::ports::DecodeOptions;
using ccs::ports::EncodeOptions;
using ccs::ports::ImageFormat;
using ccs::ports::RgbaImage;

namespace {

std::string dir() { return std::string(CCS_REPO_ROOT) + "/work/adapter"; }

RgbaImage solid(int width, int height, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
  RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.resize(image.byte_size());
  for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
    image.pixels[i + 0] = r;
    image.pixels[i + 1] = g;
    image.pixels[i + 2] = b;
    image.pixels[i + 3] = 255;
  }
  return image;
}

}  // namespace

TEST_CASE("directories can be created for a UTF-8 path containing non-ASCII") {
  const std::string target = dir() + "/嵌套/子目录";
  const auto created = ccs::adapters::win32::create_directories(target);
  CHECK(created.ok());
  if (!created.ok()) {
    std::printf("  error: %s (%s)\n", created.error().message.c_str(),
                created.error().details.c_str());
  }
  CHECK(ccs::adapters::win32::is_directory(target));
}

TEST_CASE("extended-length conversion normalises separators") {
  // Forward slashes cannot appear in a \\?\ path.
  const std::wstring converted = ccs::adapters::win32::to_extended_length(L"D:/a/b/c");
  CHECK(converted == L"\\\\?\\D:\\a\\b\\c");
  // Already-prefixed paths are passed through.
  const std::wstring already = ccs::adapters::win32::to_extended_length(L"\\\\?\\C:\\x");
  CHECK(already == L"\\\\?\\C:\\x");
}

TEST_CASE("a PNG round-trips through encode and decode") {
  CHECK(ccs::adapters::win32::create_directories(dir()).ok());
  const RgbaImage image = solid(64, 48, 10, 200, 30);
  const std::string path = join_path(dir(), "roundtrip.png");

  EncodeOptions options;
  options.format = ImageFormat::kPng;
  options.dpi = 300;
  const auto written = ccs::ports::write_image_file(path, image, options);
  CHECK(written.ok());
  if (!written.ok()) {
    std::printf("  write: %s\n", written.error().message.c_str());
    return;
  }
  WicImageDecoder decoder;
  CHECK(decoder.supports(path));
  const auto info = decoder.probe(path);
  CHECK(info.ok());
  if (!info.ok()) {
    std::printf("  probe: %s\n", info.error().message.c_str());
    return;
  }
  CHECK_EQ(info->width, 64);
  CHECK_EQ(info->height, 48);

  const auto decoded = decoder.decode(path, DecodeOptions{});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    std::printf("  decode: %s\n", decoded.error().message.c_str());
    return;
  }
  CHECK_EQ(decoded->width, 64);
  CHECK_EQ(decoded->height, 48);
  // Lossless: the centre pixel must be exactly what we wrote.
  const std::size_t centre = (static_cast<std::size_t>(24) * 64 + 32) * 4;
  CHECK_EQ(decoded->pixels[centre + 0], std::uint8_t{10});
  CHECK_EQ(decoded->pixels[centre + 1], std::uint8_t{200});
  CHECK_EQ(decoded->pixels[centre + 2], std::uint8_t{30});
  CHECK_EQ(decoded->pixels[centre + 3], std::uint8_t{255});
}

TEST_CASE("a JPEG is written with alpha flattened onto white") {
  CHECK(ccs::adapters::win32::create_directories(dir()).ok());
  RgbaImage image = solid(32, 32, 0, 0, 0);
  // Fully transparent: after flattening the file must be white, not black.
  for (std::size_t i = 3; i < image.pixels.size(); i += 4) {
    image.pixels[i] = 0;
  }
  image.has_alpha = true;
  const std::string path = join_path(dir(), "flatten.jpg");
  EncodeOptions options;
  options.format = ImageFormat::kJpeg;
  options.jpeg_quality = 100;
  const auto written = ccs::ports::write_image_file(path, image, options);
  CHECK(written.ok());
  if (!written.ok()) {
    std::printf("  write: %s\n", written.error().message.c_str());
    return;
  }
  WicImageDecoder decoder;
  const auto decoded = decoder.decode(path, DecodeOptions{});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    return;
  }
  const std::size_t centre = (static_cast<std::size_t>(16) * 32 + 16) * 4;
  // White within JPEG quantisation tolerance.
  CHECK(decoded->pixels[centre + 0] > 245);
  CHECK(decoded->pixels[centre + 1] > 245);
  CHECK(decoded->pixels[centre + 2] > 245);
}

TEST_CASE("reduced-resolution decode produces a proportionally smaller image") {
  CHECK(ccs::adapters::win32::create_directories(dir()).ok());
  const RgbaImage image = solid(400, 600, 90, 90, 200);
  const std::string path = join_path(dir(), "thumb_source.png");
  EncodeOptions options;
  options.format = ImageFormat::kPng;
  const auto written = ccs::ports::write_image_file(path, image, options);
  CHECK(written.ok());
  if (!written.ok()) {
    return;
  }
  WicImageDecoder decoder;
  DecodeOptions reduced;
  reduced.max_dimension = 100;
  const auto decoded = decoder.decode(path, reduced);
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    return;
  }
  CHECK(decoded->width <= 100);
  CHECK(decoded->height <= 100);
  // Aspect ratio preserved to within rounding.
  const double source_ratio = 400.0 / 600.0;
  const double reduced_ratio = static_cast<double>(decoded->width) / decoded->height;
  CHECK_NEAR(reduced_ratio, source_ratio, 0.02);
}

TEST_CASE("EXIF orientation transforms all eight cases") {
  // 3x2 source with a marked top-left pixel.
  RgbaImage source;
  source.width = 3;
  source.height = 2;
  source.pixels.assign(3 * 2 * 4, 0);
  auto set = [&](int x, int y, std::uint8_t value) {
    const std::size_t index = (static_cast<std::size_t>(y) * 3 + x) * 4;
    source.pixels[index + 0] = value;
    source.pixels[index + 3] = 255;
  };
  set(0, 0, 1);  // top-left marker
  set(1, 0, 2);
  set(2, 0, 3);
  set(0, 1, 4);
  set(1, 1, 5);
  set(2, 1, 6);

  auto at = [](const RgbaImage& image, int x, int y) {
    return image.pixels[(static_cast<std::size_t>(y) * image.width + x) * 4];
  };

  // kNormal: unchanged.
  {
    const auto out = ccs::adapters::apply_exif_orientation(source, ccs::ports::ExifOrientation::kNormal);
    CHECK_EQ(out.width, 3);
    CHECK_EQ(out.height, 2);
    CHECK_EQ(at(out, 0, 0), std::uint8_t{1});
  }
  // kFlipHorizontal: left/right mirrored.
  {
    const auto out =
        ccs::adapters::apply_exif_orientation(source, ccs::ports::ExifOrientation::kFlipHorizontal);
    CHECK_EQ(at(out, 2, 0), std::uint8_t{1});
    CHECK_EQ(at(out, 2, 1), std::uint8_t{4});
  }
  // kRotate180: both axes flipped.
  {
    const auto out =
        ccs::adapters::apply_exif_orientation(source, ccs::ports::ExifOrientation::kRotate180);
    CHECK_EQ(at(out, 2, 1), std::uint8_t{1});
    CHECK_EQ(at(out, 0, 0), std::uint8_t{6});
  }
  // kFlipVertical: top/bottom mirrored.
  {
    const auto out =
        ccs::adapters::apply_exif_orientation(source, ccs::ports::ExifOrientation::kFlipVertical);
    CHECK_EQ(at(out, 0, 1), std::uint8_t{1});
    CHECK_EQ(at(out, 0, 0), std::uint8_t{4});
  }
  // kRotate90Cw: axes swap, marker moves to the top-right.
  {
    const auto out =
        ccs::adapters::apply_exif_orientation(source, ccs::ports::ExifOrientation::kRotate90Cw);
    CHECK_EQ(out.width, 2);
    CHECK_EQ(out.height, 3);
    CHECK_EQ(at(out, 1, 0), std::uint8_t{1});
    CHECK_EQ(at(out, 0, 2), std::uint8_t{6});
  }
  // kRotate270Cw: marker moves to the bottom-left.
  {
    const auto out =
        ccs::adapters::apply_exif_orientation(source, ccs::ports::ExifOrientation::kRotate270Cw);
    CHECK_EQ(out.width, 2);
    CHECK_EQ(out.height, 3);
    CHECK_EQ(at(out, 0, 2), std::uint8_t{1});
  }
  // kTranspose: flip along the main diagonal.
  {
    const auto out =
        ccs::adapters::apply_exif_orientation(source, ccs::ports::ExifOrientation::kTranspose);
    CHECK_EQ(out.width, 2);
    CHECK_EQ(out.height, 3);
    CHECK_EQ(at(out, 0, 0), std::uint8_t{1});
  }
  // kTransverse: flip along the anti-diagonal; marker moves to bottom-right.
  {
    const auto out =
        ccs::adapters::apply_exif_orientation(source, ccs::ports::ExifOrientation::kTransverse);
    CHECK_EQ(out.width, 2);
    CHECK_EQ(out.height, 3);
    CHECK_EQ(at(out, 1, 2), std::uint8_t{1});
  }
}

CCS_TEST_MAIN()

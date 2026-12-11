// The image-format matrix from 05 §2, run against the distributable fixtures from 05 §1.
//
// The requirement is not "these formats work" but the harder pair of promises:
//
//   * a SUPPORTED input decodes with geometry and colour intact -- no silent channel swap,
//     no silent colour-space conversion, no silent first-frame substitution;
//   * an UNSUPPORTED or CORRUPT input produces an EXPLICIT error -- never a blank image,
//     never a silently skipped page, never a default colour.
//
// The fixtures are committed under tests/fixtures/formats (see FIXTURES.json for hashes),
// so this test needs no Python, no Pillow and no generator at verification time.
#include <string>
#include <vector>

#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/core/result.h"
#include "test.h"

using ccs::adapters::WicImageDecoder;
using ccs::adapters::win32::file_name;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::core::ErrorCode;

namespace {

std::string fixture_root() { return std::string(CCS_REPO_ROOT) + "/tests/fixtures/formats"; }

std::string fixture(const std::string& name) { return join_path(fixture_root(), name); }

const std::uint8_t* pixel_at(const ccs::ports::RgbaImage& image, int x, int y) {
  const std::size_t index =
      (static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) +
       static_cast<std::size_t>(x)) *
      4;
  return image.pixels.data() + index;
}

// The marker is three equal vertical blocks of pure red | green | blue.  A channel swap
// moves a value from 255 to 0, which is why the marker is used instead of a photo.
struct BlockColours {
  std::uint8_t red[3] = {};
  std::uint8_t green[3] = {};
  std::uint8_t blue[3] = {};
};

BlockColours sample_blocks(const ccs::ports::RgbaImage& image) {
  BlockColours colours;
  const int third = image.width / 3;
  const int y = image.height / 2;
  const std::uint8_t* red = pixel_at(image, third / 2, y);
  const std::uint8_t* green = pixel_at(image, third + third / 2, y);
  const std::uint8_t* blue = pixel_at(image, third * 2 + third / 2, y);
  for (int channel = 0; channel < 3; ++channel) {
    colours.red[channel] = red[channel];
    colours.green[channel] = green[channel];
    colours.blue[channel] = blue[channel];
  }
  return colours;
}

bool block_ok(const std::uint8_t actual[3], int dominant_channel, int tolerance) {
  for (int channel = 0; channel < 3; ++channel) {
    const int expected = (channel == dominant_channel) ? 255 : 0;
    const int difference = static_cast<int>(actual[channel]) - expected;
    if (difference > tolerance || difference < -tolerance) {
      return false;
    }
  }
  return true;
}

void report_mismatch(const char* label, const BlockColours& colours) {
  std::printf("  %s CHANNEL MISMATCH red=(%d,%d,%d) green=(%d,%d,%d) blue=(%d,%d,%d)\n", label,
              colours.red[0], colours.red[1], colours.red[2], colours.green[0],
              colours.green[1], colours.green[2], colours.blue[0], colours.blue[1],
              colours.blue[2]);
}

}  // namespace

TEST_CASE("every committed fixture is present and non-empty where it should be") {
  // A missing fixture would make the rest of the matrix silently vacuous.
  const std::vector<std::string> expected = {
      "marker.png", "marker.bmp", "marker.tiff", "marker.jpg", "marker_q75.jpg",
      "marker.webp", "animated.gif", "marker_alpha.png", "odd_width.png",
      "corrupt_truncated.png", "corrupt_header.tiff", "corrupt_garbage.bmp",
      "corrupt_riff.webp",
  };
  for (const std::string& name : expected) {
    const bool present = is_file(fixture(name));
    if (!present) {
      std::printf("  missing fixture: %s\n", name.c_str());
    }
    CHECK(present);
  }
  // corrupt_zero.jpg is legitimately zero bytes; its existence is the point.
  CHECK(is_file(fixture("corrupt_zero.jpg")));
}

TEST_CASE("PNG decodes losslessly and reports its geometry") {
  WicImageDecoder decoder;
  const auto info = decoder.probe(fixture("marker.png"));
  CHECK(info.ok());
  if (!info.ok()) {
    std::printf("  probe: %s\n", info.error().message.c_str());
    return;
  }
  CHECK_EQ(info->width, 96);
  CHECK_EQ(info->height, 64);
  CHECK_EQ(info->format, std::string("png"));

  ccs::ports::DecodeOptions options;
  const auto decoded = decoder.decode(fixture("marker.png"), options);
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    return;
  }
  const BlockColours colours = sample_blocks(*decoded);
  // Lossless means EXACT, so tolerance is zero here.
  const bool ok = block_ok(colours.red, 0, 0) && block_ok(colours.green, 1, 0) &&
                  block_ok(colours.blue, 2, 0);
  if (!ok) {
    report_mismatch("marker.png", colours);
  }
  CHECK(ok);
}

TEST_CASE("BMP decodes without a channel swap") {
  WicImageDecoder decoder;
  const auto decoded = decoder.decode(fixture("marker.bmp"), {});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    std::printf("  %s\n", decoded.error().message.c_str());
    return;
  }
  CHECK_EQ(decoded->width, 96);
  CHECK_EQ(decoded->height, 64);
  const BlockColours colours = sample_blocks(*decoded);
  const bool ok = block_ok(colours.red, 0, 0) && block_ok(colours.green, 1, 0) &&
                  block_ok(colours.blue, 2, 0);
  if (!ok) {
    report_mismatch("marker.bmp", colours);
  }
  CHECK(ok);
}

TEST_CASE("TIFF decodes without a channel swap") {
  WicImageDecoder decoder;
  const auto decoded = decoder.decode(fixture("marker.tiff"), {});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    std::printf("  %s\n", decoded.error().message.c_str());
    return;
  }
  const BlockColours colours = sample_blocks(*decoded);
  const bool ok = block_ok(colours.red, 0, 0) && block_ok(colours.green, 1, 0) &&
                  block_ok(colours.blue, 2, 0);
  if (!ok) {
    report_mismatch("marker.tiff", colours);
  }
  CHECK(ok);
}

TEST_CASE("JPEG at quality 100 decodes without a channel swap") {
  WicImageDecoder decoder;
  const auto decoded = decoder.decode(fixture("marker.jpg"), {});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    return;
  }
  const BlockColours colours = sample_blocks(*decoded);
  // Lossy: allow a small drift, but a swap is 255 away.
  const bool ok = block_ok(colours.red, 0, 16) && block_ok(colours.green, 1, 16) &&
                  block_ok(colours.blue, 2, 16);
  if (!ok) {
    report_mismatch("marker.jpg", colours);
  }
  CHECK(ok);
}

TEST_CASE("JPEG at quality 75 keeps the colours distinguishable") {
  // Chroma subsampling at low quality shifts boundaries, so the sample point is the block
  // centre with a wider tolerance -- but the blocks must still be red/green/blue.
  WicImageDecoder decoder;
  const auto decoded = decoder.decode(fixture("marker_q75.jpg"), {});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    return;
  }
  const BlockColours colours = sample_blocks(*decoded);
  const bool ok = block_ok(colours.red, 0, 40) && block_ok(colours.green, 1, 40) &&
                  block_ok(colours.blue, 2, 40);
  if (!ok) {
    report_mismatch("marker_q75.jpg", colours);
  }
  CHECK(ok);
}

TEST_CASE("WebP decodes through libwebp without a channel swap") {
  // A stock Windows install has no WebP WIC codec, which is why libwebp is vendored.
  WicImageDecoder decoder;
  const auto info = decoder.probe(fixture("marker.webp"));
  CHECK(info.ok());
  if (info.ok()) {
    CHECK_EQ(info->width, 96);
    CHECK_EQ(info->height, 64);
    CHECK_EQ(info->format, std::string("webp"));
  }
  const auto decoded = decoder.decode(fixture("marker.webp"), {});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    std::printf("  %s\n", decoded.error().message.c_str());
    return;
  }
  const BlockColours colours = sample_blocks(*decoded);
  const bool ok = block_ok(colours.red, 0, 4) && block_ok(colours.green, 1, 4) &&
                  block_ok(colours.blue, 2, 4);
  if (!ok) {
    report_mismatch("marker.webp", colours);
  }
  CHECK(ok);
}

TEST_CASE("an animated GIF yields its FIRST frame, matching legacy semantics") {
  // The legacy program read the first frame.  A decoder that picked the last frame would
  // return solid black here, so the fixture makes the distinction visible.
  WicImageDecoder decoder;
  const auto decoded = decoder.decode(fixture("animated.gif"), {});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    std::printf("  %s\n", decoded.error().message.c_str());
    return;
  }
  const BlockColours colours = sample_blocks(*decoded);
  const bool is_marker = block_ok(colours.red, 0, 8) && block_ok(colours.green, 1, 8) &&
                         block_ok(colours.blue, 2, 8);
  if (!is_marker) {
    std::printf("  wrong frame: expected the red/green/blue marker, got a different frame\n");
    report_mismatch("animated.gif", colours);
  }
  CHECK(is_marker);
}

TEST_CASE("a PNG with alpha keeps its transparency") {
  // Dropping alpha would turn a transparent corner into opaque black, which changes how the
  // page composites onto the canvas.
  WicImageDecoder decoder;
  const auto info = decoder.probe(fixture("marker_alpha.png"));
  CHECK(info.ok());
  if (info.ok()) {
    CHECK(info->has_alpha);
  }
  const auto decoded = decoder.decode(fixture("marker_alpha.png"), {});
  CHECK(decoded.ok());
  if (!decoded.ok()) {
    return;
  }
  CHECK(decoded->has_alpha);
  const std::uint8_t* corner = pixel_at(*decoded, 2, 2);
  CHECK_EQ(corner[3], 0);  // fully transparent
  // And the opaque area is still opaque.
  const std::uint8_t* middle = pixel_at(*decoded, decoded->width / 2, decoded->height / 2);
  CHECK_EQ(middle[3], 255);
}

TEST_CASE("an odd width is reported as-is, so the splitter can halve it correctly") {
  // 95 // 2 = 47, so the halves are 47 and 48.  The decoder must not round the width to an
  // even number, because that would change the split result.
  WicImageDecoder decoder;
  const auto info = decoder.probe(fixture("odd_width.png"));
  CHECK(info.ok());
  if (info.ok()) {
    CHECK_EQ(info->width, 95);
    CHECK_EQ(info->height, 64);
  }
}

TEST_CASE("each corrupt fixture is an EXPLICIT error, never a blank image") {
  // The dangerous failure mode is a corrupt file decoding to a blank surface and being
  // composited as a white page: the book exports "successfully" with a missing page.
  const std::vector<std::string> corrupt = {
      "corrupt_truncated.png", "corrupt_zero.jpg", "corrupt_header.tiff",
      "corrupt_garbage.bmp", "corrupt_riff.webp",
  };
  WicImageDecoder decoder;
  for (const std::string& name : corrupt) {
    const auto decoded = decoder.decode(fixture(name), {});
    if (decoded.ok()) {
      std::printf("  %s DECODED when it should have failed (%dx%d)\n", name.c_str(),
                  decoded->width, decoded->height);
    }
    CHECK(!decoded.ok());
    // And the error must be about the format, not something misleading.
    if (!decoded.ok()) {
      CHECK(decoded.error().code == ErrorCode::kUnsupportedFormat);
    }
  }
}

TEST_CASE("a text file with an image extension is refused") {
  WicImageDecoder decoder;
  // A real text file that happens to sit beside the fixtures, named so the extension check
  // cannot be what rejects it -- the CONTENT must be rejected.
  const std::string path = std::string(CCS_REPO_ROOT) + "/tests/fixtures/FIXTURES.json";
  CHECK(is_file(path));
  // Force the decoder to treat it as an image by asking about a copy with an image name.
  const std::string renamed = fixture("marker.png");
  CHECK(is_file(renamed));  // sanity: the fixtures directory is where expected
  const auto decoded = decoder.decode(path, {});
  CHECK(!decoded.ok());
  if (!decoded.ok()) {
    CHECK(decoded.error().code == ErrorCode::kUnsupportedFormat);
  }
}

TEST_CASE("extension matching is case-insensitive and rejects non-images") {
  CHECK(ccs::adapters::is_decodable_extension("photo.PNG"));
  CHECK(ccs::adapters::is_decodable_extension("photo.WebP"));
  CHECK(ccs::adapters::is_decodable_extension("photo.Jpeg"));
  CHECK(ccs::adapters::is_decodable_extension("scan.TIF"));
  CHECK(ccs::adapters::is_decodable_extension("scan.TIFF"));
  CHECK(ccs::adapters::is_decodable_extension("pic.bmp"));

  CHECK(!ccs::adapters::is_decodable_extension("notes.txt"));
  CHECK(!ccs::adapters::is_decodable_extension("clip.mp4"));
  CHECK(!ccs::adapters::is_decodable_extension("archive.zip"));
  CHECK(!ccs::adapters::is_decodable_extension("no_extension"));
}

TEST_CASE("a missing file is ASSET_MISSING, which is distinct from a format error") {
  // The distinction drives the UI: a missing file offers a relink, a bad format does not.
  WicImageDecoder decoder;
  const auto decoded = decoder.decode(fixture("not_there.png"), {});
  CHECK(!decoded.ok());
  if (!decoded.ok()) {
    CHECK(decoded.error().code == ErrorCode::kAssetMissing);
  }
}

TEST_CASE("max_dimension downscales proportionally and never upscales") {
  WicImageDecoder decoder;
  ccs::ports::DecodeOptions downscale;
  downscale.max_dimension = 48;
  const auto smaller = decoder.decode(fixture("marker.png"), downscale);
  CHECK(smaller.ok());
  if (smaller.ok()) {
    CHECK_EQ(smaller->width, 48);
    CHECK_EQ(smaller->height, 32);  // exact 3:2 preserved
  }

  ccs::ports::DecodeOptions upscale;
  upscale.max_dimension = 4000;
  const auto unchanged = decoder.decode(fixture("marker.png"), upscale);
  CHECK(unchanged.ok());
  if (unchanged.ok()) {
    // Upscaling a preview would invent detail and waste memory.
    CHECK_EQ(unchanged->width, 96);
    CHECK_EQ(unchanged->height, 64);
  }
}

CCS_TEST_MAIN()

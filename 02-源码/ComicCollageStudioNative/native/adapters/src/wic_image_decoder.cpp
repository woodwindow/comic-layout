#include "ccs/adapters/wic_image_decoder.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <utility>
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "webp/decode.h"

using Microsoft::WRL::ComPtr;

namespace ccs::adapters {
namespace {

constexpr PROPID kMetadataOrientation = 274;  // EXIF Orientation

// HRESULT -> Error, with the failing step named so a log says what broke.
//
// The code matters, not just the message: the UI offers a RELINK when an asset is missing
// and a format explanation when the format is wrong.  Collapsing every failure to
// kUnsupportedFormat told the user to convert a file that simply was not there -- observed
// by the format-matrix test, which is why the mapping is explicit here.
core::Error hresult_error(HRESULT hr, const char* what, const std::string& path) {
  core::ErrorCode code = core::ErrorCode::kUnsupportedFormat;
  const char* hint = "";
  switch (hr) {
    case HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND):
    case HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND):
    case HRESULT_FROM_WIN32(ERROR_INVALID_NAME):
      code = core::ErrorCode::kAssetMissing;
      hint = "（文件或路径不存在）";
      break;
    case HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED):
    case HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION):
    case HRESULT_FROM_WIN32(ERROR_LOCK_VIOLATION):
      // Not a missing file and not a bad format: the file is there but unreadable.
      code = core::ErrorCode::kPermissionDenied;
      hint = "（无权读取，或文件被其他程序占用）";
      break;
    case HRESULT_FROM_WIN32(ERROR_DISK_FULL):
    case HRESULT_FROM_WIN32(ERROR_HANDLE_DISK_FULL):
      code = core::ErrorCode::kDiskFull;
      hint = "（磁盘空间不足）";
      break;
    case E_OUTOFMEMORY:  // 0x8007000E, also WINCODEC_ERR_OUTOFMEMORY
      code = core::ErrorCode::kMemoryLimit;
      hint = "（内存不足）";
      break;
    case WINCODEC_ERR_BADHEADER:
    case WINCODEC_ERR_BADIMAGE:
    case WINCODEC_ERR_UNKNOWNIMAGEFORMAT:
    case WINCODEC_ERR_COMPONENTNOTFOUND:
      code = core::ErrorCode::kUnsupportedFormat;
      hint = "（文件损坏或格式不受支持）";
      break;
    default:
      break;
  }

  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%08lX", static_cast<unsigned long>(hr));
  return core::Error::make(code, std::string(what) + hint + "（HRESULT 0x" + buffer + "）",
                           "path=" + path);
}

bool has_extension(const std::string& path, std::initializer_list<const char*> extensions) {
  const std::string ext = win32::file_extension(path);
  std::string lowered = ext;
  std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) {
    return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  });
  for (const char* candidate : extensions) {
    if (lowered == candidate) {
      return true;
    }
  }
  return false;
}

bool is_webp(const std::string& path) { return has_extension(path, {".webp"}); }

// Ensure COM/WIC is initialised for the calling thread.
//
// COM is initialised once per thread and deliberately NEVER uninitialised.  An earlier
// version paired CoInitializeEx/CoUninitialize per call, which was wrong here: the
// decoder caches an IWICImagingFactory in a member, so a later call's CoUninitialize
// tore down the apartment that the cached factory (and any object created from it)
// still belonged to, and the next use crashed inside WIC.  Balanced-per-call COM is
// only safe when no COM object outlives the pair.
struct ComScope {
  HRESULT result = E_FAIL;

  ComScope() {
    result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // RPC_E_CHANGED_MODE means this thread already has an apartment of another model,
    // which is fine: WIC works in both.  S_FALSE means we are already initialised.
    if (result == RPC_E_CHANGED_MODE || result == S_FALSE) {
      result = S_OK;
    }
  }
  ~ComScope() = default;
  [[nodiscard]] bool ok() const { return SUCCEEDED(result); }
};

// Read EXIF orientation from a decoder frame.
ports::ExifOrientation read_orientation(IWICBitmapFrameDecode* frame) {
  ComPtr<IWICMetadataQueryReader> reader;
  if (FAILED(frame->GetMetadataQueryReader(&reader)) || reader == nullptr) {
    return ports::ExifOrientation::kNormal;
  }
  PROPVARIANT value;
  PropVariantInit(&value);
  ports::ExifOrientation orientation = ports::ExifOrientation::kNormal;
  if (SUCCEEDED(reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value))) {
    if (value.vt == VT_UI2 && value.uiVal >= 1 && value.uiVal <= 8) {
      orientation = static_cast<ports::ExifOrientation>(value.uiVal);
    }
  }
  PropVariantClear(&value);
  return orientation;
}

// Read DPI from the frame, if present.
void read_dpi(IWICBitmapFrameDecode* frame, ports::ImageInfo& info) {
  double dpi_x = 0.0;
  double dpi_y = 0.0;
  if (SUCCEEDED(frame->GetResolution(&dpi_x, &dpi_y)) && dpi_x > 1.0 && dpi_y > 1.0) {
    info.has_dpi = true;
    info.dpi_x = dpi_x;
    info.dpi_y = dpi_y;
  }
}

bool orientation_swaps_axes(ports::ExifOrientation orientation) {
  switch (orientation) {
    case ports::ExifOrientation::kTranspose:
    case ports::ExifOrientation::kRotate90Cw:
    case ports::ExifOrientation::kTransverse:
    case ports::ExifOrientation::kRotate270Cw:
      return true;
    default:
      return false;
  }
}

// Decode a WebP file through libwebp.
core::Result<ports::RgbaImage> decode_webp(const std::string& path) {
  const auto bytes = win32::read_file(path);
  if (!bytes.ok()) {
    return bytes.error();
  }
  int width = 0;
  int height = 0;
  if (WebPGetInfo(bytes->data(), bytes->size(), &width, &height) == 0) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "WebP 文件损坏或格式无效。",
                             path);
  }
  if (width <= 0 || height <= 0) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "WebP 尺寸无效。", path);
  }

  ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.pixels.resize(static_cast<std::size_t>(width) * height * 4);

  // Decode straight to RGBA; VP8X may carry alpha, VP8/VP8L report it via features.
  std::uint8_t* decoded = WebPDecodeRGBAInto(bytes->data(), bytes->size(), image.pixels.data(),
                                             image.pixels.size(), width * 4);
  if (decoded == nullptr) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "WebP 解码失败。", path);
  }

  WebPBitstreamFeatures features{};
  if (WebPGetFeatures(bytes->data(), bytes->size(), &features) == VP8_STATUS_OK) {
    image.has_alpha = features.has_alpha != 0;
  }
  return image;
}

}  // namespace

// Read the parts of the metadata that both probe() and decode() need, from an
// already-open frame.  Keeping this separate avoids probe() re-entering COM
// initialisation while decode() still holds objects from that apartment: the earlier
// version called probe() from inside decode(), whose nested ComScope destroyed the
// apartment the caller was still using, which crashed.
std::optional<ports::ImageInfo> read_frame_metadata(IWICBitmapFrameDecode* frame) {
  if (frame == nullptr) {
    return std::nullopt;
  }
  ports::ImageInfo info;
  info.orientation = read_orientation(frame);
  read_dpi(frame, info);

  WICPixelFormatGUID format{};
  if (SUCCEEDED(frame->GetPixelFormat(&format))) {
    info.has_alpha = IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA) ||
                     IsEqualGUID(format, GUID_WICPixelFormat32bppPBGRA) ||
                     IsEqualGUID(format, GUID_WICPixelFormat64bppRGBA) ||
                     IsEqualGUID(format, GUID_WICPixelFormat8bppAlpha) ||
                     IsEqualGUID(format, GUID_WICPixelFormat32bppRGBA);
  }
  return info;
}

bool is_decodable_extension(const std::string& utf8_path) {
  return has_extension(utf8_path, {".png", ".jpg", ".jpeg", ".bmp", ".webp", ".tif", ".tiff",
                                   ".gif"});
}

ports::RgbaImage apply_exif_orientation(const ports::RgbaImage& source,
                                        ports::ExifOrientation orientation) {
  if (orientation == ports::ExifOrientation::kNormal || !source.valid()) {
    return source;
  }
  ports::RgbaImage result;
  const bool swap = orientation_swaps_axes(orientation);
  result.width = swap ? source.height : source.width;
  result.height = swap ? source.width : source.height;
  result.has_alpha = source.has_alpha;
  result.pixels.resize(source.pixels.size());

  const int sw = source.width;
  const int sh = source.height;
  const int dw = result.width;

  for (int y = 0; y < sh; ++y) {
    for (int x = 0; x < sw; ++x) {
      int dx = x;
      int dy = y;
      switch (orientation) {
        case ports::ExifOrientation::kFlipHorizontal:
          dx = sw - 1 - x;
          dy = y;
          break;
        case ports::ExifOrientation::kRotate180:
          dx = sw - 1 - x;
          dy = sh - 1 - y;
          break;
        case ports::ExifOrientation::kFlipVertical:
          dx = x;
          dy = sh - 1 - y;
          break;
        case ports::ExifOrientation::kTranspose:
          // Flip along the main diagonal.
          dx = y;
          dy = x;
          break;
        case ports::ExifOrientation::kRotate90Cw:
          dx = sh - 1 - y;
          dy = x;
          break;
        case ports::ExifOrientation::kTransverse:
          // Flip along the anti-diagonal.
          dx = sh - 1 - y;
          dy = sw - 1 - x;
          break;
        case ports::ExifOrientation::kRotate270Cw:
          dx = y;
          dy = sw - 1 - x;
          break;
        default:
          break;
      }
      if (dx < 0 || dx >= dw || dy < 0 || dy >= result.height) {
        continue;
      }
      const std::size_t src_index = (static_cast<std::size_t>(y) * sw + x) * 4;
      const std::size_t dst_index = (static_cast<std::size_t>(dy) * dw + dx) * 4;
      std::memcpy(&result.pixels[dst_index], &source.pixels[src_index], 4);
    }
  }
  return result;
}

std::optional<ports::ImageInfo> read_frame_metadata(IWICBitmapFrameDecode* frame);
struct WicImageDecoder::Impl {
  ComPtr<IWICImagingFactory> factory;

  [[nodiscard]] bool ensure_factory() {
    if (factory != nullptr) {
      return true;
    }
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&factory))) ||
           SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&factory)));
  }

  [[nodiscard]] core::Result<ComPtr<IWICBitmapDecoder>> open_decoder(const std::string& path) {
    if (!ensure_factory()) {
      return core::Error::make(core::ErrorCode::kRuntimeUnavailable,
                               "无法创建 WIC 工厂（Windows 图像组件不可用）。", path);
    }
    const auto wide = win32::to_wide(path);
    if (!wide.ok()) {
      return wide.error();
    }
    ComPtr<IWICBitmapDecoder> decoder;
    const HRESULT hr = factory->CreateDecoderFromFilename(
        win32::to_extended_length(*wide).c_str(), nullptr, GENERIC_READ,
        WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || decoder == nullptr) {
      return hresult_error(hr, "无法用 WIC 打开图片", path);
    }
    return decoder;
  }
};

WicImageDecoder::WicImageDecoder() : impl_(std::make_unique<Impl>()) {}
WicImageDecoder::~WicImageDecoder() = default;

bool WicImageDecoder::supports(const std::string& utf8_path) {
  return is_decodable_extension(utf8_path);
}

core::Result<ports::ImageInfo> WicImageDecoder::probe(const std::string& utf8_path) {
  if (!supports(utf8_path)) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "不支持的图片格式。", utf8_path);
  }
  ComScope com;
  if (!com.ok()) {
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable, "无法初始化 COM。", utf8_path);
  }

  ports::ImageInfo info;

  // WebP has no WIC codec on a stock install; read the header with libwebp.
  if (is_webp(utf8_path)) {
    const auto bytes = win32::read_file(utf8_path);
    if (!bytes.ok()) {
      return bytes.error();
    }
    WebPBitstreamFeatures features{};
    if (WebPGetFeatures(bytes->data(), bytes->size(), &features) != VP8_STATUS_OK) {
      return core::Error::make(core::ErrorCode::kUnsupportedFormat, "WebP 文件损坏。",
                               utf8_path);
    }
    info.width = features.width;
    info.height = features.height;
    info.has_alpha = features.has_alpha != 0;
    info.format = "webp";
    // WebP carries no DPI we need; image->PDF falls back to 72 like the legacy code.
    return info;
  }

  const auto decoder = impl_->open_decoder(utf8_path);
  if (!decoder.ok()) {
    return decoder.error();
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED((*decoder)->GetFrame(0, &frame)) || frame == nullptr) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "无法读取图片帧。", utf8_path);
  }
  UINT width = 0;
  UINT height = 0;
  if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "图片尺寸无效。", utf8_path);
  }

  if (const auto metadata = read_frame_metadata(frame.Get()); metadata.has_value()) {
    info.orientation = metadata->orientation;
    info.has_dpi = metadata->has_dpi;
    info.dpi_x = metadata->dpi_x;
    info.dpi_y = metadata->dpi_y;
    info.has_alpha = metadata->has_alpha;
  }

  // The layout stage needs the *upright* dimensions, because the legacy program
  // called ImageOps.exif_transpose before measuring.
  if (orientation_swaps_axes(info.orientation)) {
    info.width = static_cast<std::int32_t>(height);
    info.height = static_cast<std::int32_t>(width);
  } else {
    info.width = static_cast<std::int32_t>(width);
    info.height = static_cast<std::int32_t>(height);
  }

  const std::string ext = win32::file_extension(utf8_path);
  info.format = ext.empty() ? "unknown" : ext.substr(1);
  return info;
}

core::Result<ports::RgbaImage> WicImageDecoder::decode(const std::string& utf8_path,
                                                       const ports::DecodeOptions& options) {
  if (!supports(utf8_path)) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "不支持的图片格式。", utf8_path);
  }
  ComScope com;
  if (!com.ok()) {
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable, "无法初始化 COM。", utf8_path);
  }

  if (is_webp(utf8_path)) {
    auto image = decode_webp(utf8_path);
    if (!image.ok()) {
      return image.error();
    }
    // libwebp reports EXIF orientation in the container, but the legacy program's
    // WebP path only ever used it upright; keeping kNormal is the compatible choice.
    return image;
  }

  const auto decoder = impl_->open_decoder(utf8_path);
  if (!decoder.ok()) {
    return decoder.error();
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED((*decoder)->GetFrame(0, &frame)) || frame == nullptr) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "无法读取图片帧。", utf8_path);
  }

  UINT source_width = 0;
  UINT source_height = 0;
  if (FAILED(frame->GetSize(&source_width, &source_height)) || source_width == 0 ||
      source_height == 0) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "图片尺寸无效。", utf8_path);
  }

  // Reduced-resolution decode for thumbnails.  WIC can do this without decoding the
  // full bitmap, which is why folder scanning stays responsive on large pages.
  IWICBitmapSource* source = frame.Get();
  ComPtr<IWICBitmapScaler> scaler;
  const UINT longest_side = std::max(source_width, source_height);
  if (options.max_dimension > 0 && longest_side > static_cast<UINT>(options.max_dimension)) {
    const double ratio = static_cast<double>(options.max_dimension) /
                         static_cast<double>(longest_side);
    const UINT target_width =
        std::max<UINT>(1, static_cast<UINT>(source_width * ratio));
    const UINT target_height =
        std::max<UINT>(1, static_cast<UINT>(source_height * ratio));
    if (SUCCEEDED(impl_->factory->CreateBitmapScaler(&scaler)) && scaler != nullptr) {
      if (SUCCEEDED(scaler->Initialize(frame.Get(), target_width, target_height,
                                       WICBitmapInterpolationModeFant))) {
        source = scaler.Get();
      }
    }
  }

  // Normalise to 32bppBGRA and swap to straight RGBA afterwards.
  //
  // The pixel format GUIDs are easy to get wrong: GUID_WICPixelFormat32bppRGBA asks WIC
  // for "RGBA" but the converter's output layout in memory on this platform follows the
  // BGRA descriptor, and asking for RGBA produced byte-swapped channels (verified
  // against Pillow, which read red and blue exchanged).  Converting to BGRA and doing
  // the swap explicitly here makes the channel order unambiguous.
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(impl_->factory->CreateFormatConverter(&converter)) || converter == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法创建 WIC 格式转换器。",
                             utf8_path);
  }
  if (FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat,
                             "无法把图片转换为 BGRA（可能是不支持的颜色空间）。", utf8_path);
  }

  UINT width = 0;
  UINT height = 0;
  if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "转换后尺寸无效。", utf8_path);
  }

  ports::RgbaImage image;
  image.width = static_cast<std::int32_t>(width);
  image.height = static_cast<std::int32_t>(height);
  image.pixels.resize(static_cast<std::size_t>(width) * height * 4);
  const UINT stride = width * 4;
  if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(image.pixels.size()),
                                   image.pixels.data()))) {
    return core::Error::make(core::ErrorCode::kInternalError, "读取像素失败。", utf8_path);
  }
  // BGRA -> RGBA.
  for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
    std::swap(image.pixels[i + 0], image.pixels[i + 2]);
  }

  const auto decoded_info = read_frame_metadata(frame.Get());
  if (decoded_info.has_value()) {
    image.has_alpha = decoded_info->has_alpha;
  }

  if (options.apply_exif) {
    const ports::ExifOrientation orientation = decoded_info.has_value()
                                                   ? decoded_info->orientation
                                                   : ports::ExifOrientation::kNormal;
    image = apply_exif_orientation(image, orientation);
  }
  return image;
}

}  // namespace ccs::adapters

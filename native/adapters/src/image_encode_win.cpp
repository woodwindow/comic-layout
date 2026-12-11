#include "ccs/ports/image_encode.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "webp/encode.h"

using Microsoft::WRL::ComPtr;

namespace ccs::ports {
namespace {

core::Error hresult_error(HRESULT hr, const char* what, const std::string& path) {
  char code[16];
  std::snprintf(code, sizeof(code), "%08lX", static_cast<unsigned long>(hr));
  return core::Error::make(core::ErrorCode::kPermissionDenied,
                           std::string(what) + "（HRESULT 0x" + code + "）", "path=" + path);
}

struct ComScope {
  HRESULT result = E_FAIL;
  bool needs_uninit = false;
  ComScope() {
    result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    needs_uninit = false;  // never uninitialise: COM objects outlive this scope
    if (result == RPC_E_CHANGED_MODE) {
      result = S_OK;
    }
  }
  ~ComScope() {
    if (needs_uninit) {
      CoUninitialize();
    }
  }
};

// Flatten RGBA onto white, matching the legacy
//   bg = Image.new("RGB", size, "white"); bg.paste(image, mask=image.getchannel("A"))
void flatten_onto_white(RgbaImage& image) {
  for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
    const int alpha = image.pixels[i + 3];
    if (alpha == 255) {
      continue;
    }
    // Composite over white: out = src * a + 255 * (1 - a)
    for (int channel = 0; channel < 3; ++channel) {
      const int source = image.pixels[i + static_cast<std::size_t>(channel)];
      image.pixels[i + static_cast<std::size_t>(channel)] =
          static_cast<std::uint8_t>((source * alpha + 255 * (255 - alpha) + 127) / 255);
    }
    image.pixels[i + 3] = 255;
  }
  image.has_alpha = false;
}

// Write a PNG using WIC.
core::Result<std::vector<std::uint8_t>> encode_png_wic(const RgbaImage& image,
                                                     const EncodeOptions& options,
                                                     const std::string& hint_path) {
  ComScope com;
  if (FAILED(com.result)) {
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable, "无法初始化 COM。", hint_path);
  }
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory))) &&
      FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory)))) {
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable, "无法创建 WIC 工厂。",
                             hint_path);
  }

  ComPtr<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || stream == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法创建输出流。", hint_path);
  }

  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
      encoder == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法创建 PNG 编码器。", hint_path);
  }
  if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法初始化 PNG 编码器。",
                             hint_path);
  }
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> properties;
  if (FAILED(encoder->CreateNewFrame(&frame, &properties)) || frame == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法创建 PNG 帧。", hint_path);
  }
  if (FAILED(frame->Initialize(properties.Get()))) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法初始化 PNG 帧。", hint_path);
  }
  if (FAILED(frame->SetSize(static_cast<UINT>(image.width), static_cast<UINT>(image.height)))) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "PNG 尺寸无效。", hint_path);
  }

  // The DPI goes into the file's metadata only.  The pixel dimensions are already
  // fixed by the legacy 300-DPI canvas table, so this must not scale anything.
  const double dpi = options.dpi > 0 ? static_cast<double>(options.dpi) : 300.0;
  frame->SetResolution(dpi, dpi);

  // WIC's GUID_WICPixelFormat32bppRGBA descriptor means "R,G,B,A in memory order" but
  // this build's PNG encoder only accepts the BGRA descriptor, so the channel order is
  // converted explicitly.  Writing with 32bppRGBA directly produced a byte-swapped
  // image (verified against Pillow: red and blue were exchanged), which is why the
  // conversion is explicit rather than trusted to the format GUID.
  std::vector<std::uint8_t> bgra(image.pixels.size());
  for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
    bgra[i + 0] = image.pixels[i + 2];  // B
    bgra[i + 1] = image.pixels[i + 1];  // G
    bgra[i + 2] = image.pixels[i + 0];  // R
    bgra[i + 3] = image.pixels[i + 3];  // A
  }

  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetPixelFormat(&format))) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "PNG 不支持该像素格式。",
                             hint_path);
  }
  const UINT stride = static_cast<UINT>(image.width) * 4;
  if (FAILED(frame->WritePixels(static_cast<UINT>(image.height), stride,
                                static_cast<UINT>(bgra.size()), bgra.data()))) {
    return core::Error::make(core::ErrorCode::kInternalError, "写入 PNG 像素失败。", hint_path);
  }
  if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
    return core::Error::make(core::ErrorCode::kInternalError, "提交 PNG 失败。", hint_path);
  }

  // Pull the bytes back out of the HGLOBAL.
  HGLOBAL memory = nullptr;
  if (FAILED(GetHGlobalFromStream(stream.Get(), &memory)) || memory == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法读取 PNG 数据。", hint_path);
  }
  const SIZE_T size = GlobalSize(memory);
  const void* data = GlobalLock(memory);
  if (data == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法锁定 PNG 数据。", hint_path);
  }
  std::vector<std::uint8_t> bytes(static_cast<const std::uint8_t*>(data),
                                  static_cast<const std::uint8_t*>(data) + size);
  GlobalUnlock(memory);
  return bytes;
}

// JPEG through WIC.  WIC's JPEG encoder is available on every Windows install, so no
// extra dependency is needed for the cover exporter's .jpg option.
core::Result<std::vector<std::uint8_t>> encode_jpeg_wic(RgbaImage image,
                                                       const EncodeOptions& options,
                                                       const std::string& hint_path) {
  // JPEG has no alpha: composite onto white exactly as the legacy cover export did.
  flatten_onto_white(image);

  ComScope com;
  if (FAILED(com.result)) {
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable, "无法初始化 COM。", hint_path);
  }
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory))) &&
      FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory)))) {
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable, "无法创建 WIC 工厂。",
                             hint_path);
  }

  ComPtr<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || stream == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法创建输出流。", hint_path);
  }
  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) ||
      encoder == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法创建 JPEG 编码器。",
                             hint_path);
  }
  if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法初始化 JPEG 编码器。",
                             hint_path);
  }
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> properties;
  if (FAILED(encoder->CreateNewFrame(&frame, &properties)) || frame == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法创建 JPEG 帧。", hint_path);
  }

  // Quality option, clamped to 1-100.
  const float quality =
      static_cast<float>(std::clamp(options.jpeg_quality, 1, 100)) / 100.0f;
  PROPBAG2 option{};
  option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
  VARIANT value;
  VariantInit(&value);
  value.vt = VT_R4;
  value.fltVal = quality;
  properties->Write(1, &option, &value);
  VariantClear(&value);

  if (FAILED(frame->Initialize(properties.Get()))) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法初始化 JPEG 帧。", hint_path);
  }
  if (FAILED(frame->SetSize(static_cast<UINT>(image.width), static_cast<UINT>(image.height)))) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "JPEG 尺寸无效。", hint_path);
  }
  const double dpi = options.dpi > 0 ? static_cast<double>(options.dpi) : 300.0;
  frame->SetResolution(dpi, dpi);

  WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
  if (FAILED(frame->SetPixelFormat(&format))) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat, "JPEG 不支持该像素格式。",
                             hint_path);
  }
  // WIC asked for 24bppBGR; convert RGBA to BGR in place for the write.
  std::vector<std::uint8_t> bgr(static_cast<std::size_t>(image.width) * image.height * 3);
  for (std::size_t i = 0, o = 0; i + 3 < image.pixels.size(); i += 4, o += 3) {
    bgr[o + 0] = image.pixels[i + 2];
    bgr[o + 1] = image.pixels[i + 1];
    bgr[o + 2] = image.pixels[i + 0];
  }
  const UINT stride = static_cast<UINT>(image.width) * 3;
  if (FAILED(frame->WritePixels(static_cast<UINT>(image.height), stride,
                                static_cast<UINT>(bgr.size()), bgr.data()))) {
    return core::Error::make(core::ErrorCode::kInternalError, "写入 JPEG 像素失败。", hint_path);
  }
  if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
    return core::Error::make(core::ErrorCode::kInternalError, "提交 JPEG 失败。", hint_path);
  }

  HGLOBAL memory = nullptr;
  if (FAILED(GetHGlobalFromStream(stream.Get(), &memory)) || memory == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法读取 JPEG 数据。", hint_path);
  }
  const SIZE_T size = GlobalSize(memory);
  const void* data = GlobalLock(memory);
  if (data == nullptr) {
    return core::Error::make(core::ErrorCode::kInternalError, "无法锁定 JPEG 数据。", hint_path);
  }
  std::vector<std::uint8_t> bytes(static_cast<const std::uint8_t*>(data),
                                  static_cast<const std::uint8_t*>(data) + size);
  GlobalUnlock(memory);
  return bytes;
}

}  // namespace

const char* image_format_name(ImageFormat format) noexcept {
  return format == ImageFormat::kPng ? "png" : "jpeg";
}

ImageFormat image_format_from_extension(const std::string& path) noexcept {
  std::string ext = adapters::win32::file_extension(path);
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
    return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  });
  if (ext == ".jpg" || ext == ".jpeg") {
    return ImageFormat::kJpeg;
  }
  return ImageFormat::kPng;
}

core::Result<std::vector<std::uint8_t>> encode_image(const RgbaImage& image,
                                                    const EncodeOptions& options) {
  if (!image.valid()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "图像数据无效，无法编码。");
  }
  if (options.format == ImageFormat::kJpeg) {
    return encode_jpeg_wic(image, options, "<memory>");
  }
  RgbaImage source = image;
  if (options.flatten_white && !source.has_alpha) {
    flatten_onto_white(source);
  }
  return encode_png_wic(source, options, "<memory>");
}

core::Result<void> write_image_file(const std::string& utf8_path, const RgbaImage& image,
                                   const EncodeOptions& options) {
  auto bytes = encode_image(image, options);
  if (!bytes.ok()) {
    return bytes.error();
  }
  const std::string directory = adapters::win32::parent_path(utf8_path);
  if (!directory.empty()) {
    const auto created = adapters::win32::create_directories(directory);
    if (!created.ok()) {
      return created.error();
    }
  }
  return adapters::win32::write_file_atomic(utf8_path, *bytes);
}

}  // namespace ccs::ports

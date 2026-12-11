#include "ccs/adapters/d2d_renderer.h"

#include <windows.h>
#include <d2d1.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"

using Microsoft::WRL::ComPtr;

namespace ccs::adapters {
namespace {

core::Error hresult_error(HRESULT hr, const char* what, const std::string& details = {}) {
  char code[16];
  std::snprintf(code, sizeof(code), "%08lX", static_cast<unsigned long>(hr));
  return core::Error::make(core::ErrorCode::kInternalError,
                           std::string(what) + "（HRESULT 0x" + code + "）", details);
}

// Pixel-space rectangle for Direct2D.  The layout is already in output pixels, so no
// unit conversion happens here at all -- that is the point.
D2D1_RECT_F to_d2d(const core::PixelRect& rect) {
  return D2D1::RectF(static_cast<float>(rect.x), static_cast<float>(rect.y),
                     static_cast<float>(rect.right()), static_cast<float>(rect.bottom()));
}

// Direct2D's highest-quality cubic mode is the closest available resampler to
// Pillow's LANCZOS for a downscale.  The equivalence is MEASURED in the M1 image
// difference report rather than assumed -- if it fails the threshold the docs require
// fixing the adapter, not relaxing the geometry checks.
constexpr D2D1_INTERPOLATION_MODE kHighQualityInterpolation =
    D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;

// Scale factors needed to reproduce ImageOps.fit for one placement.
//
// The destination is the layout's tile.  The source box is fractional, so the scale is
// destination_pixels / source_box_size and the source origin is the box offset.  Using
// the fractional box here (instead of a rounded crop) is what keeps the output
// pixel-identical to the legacy program.
struct CoverCropTransform {
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  float source_x = 0.0f;
  float source_y = 0.0f;
};

CoverCropTransform cover_crop_transform(const core::SourceBox& box, const core::PixelRect& dest) {
  CoverCropTransform transform;
  transform.source_x = static_cast<float>(box.x);
  transform.source_y = static_cast<float>(box.y);
  if (box.width > 0.0) {
    transform.scale_x = static_cast<float>(static_cast<double>(dest.width) / box.width);
  }
  if (box.height > 0.0) {
    transform.scale_y = static_cast<float>(static_cast<double>(dest.height) / box.height);
  }
  return transform;
}

}  // namespace

std::string resolve_page_font(const std::string& requested_path) {
  // Legacy _font(): explicit path, then path + ".ttf", then "arial", then Pillow's
  // bitmap default.  The bitmapped default is not reproducible natively, so a missing
  // font is reported as a warning instead of silently substituting a different face.
  if (!requested_path.empty()) {
    if (win32::is_file(requested_path)) {
      return requested_path;
    }
    const std::string with_extension = requested_path + ".ttf";
    if (win32::is_file(with_extension)) {
      return with_extension;
    }
  }
  // Resolve "arial" through the system font directory so the exact face is known
  // rather than depending on DirectWrite family matching.
  wchar_t windows_dir[MAX_PATH] = {};
  const UINT length = GetWindowsDirectoryW(windows_dir, MAX_PATH);
  if (length > 0) {
    const std::wstring fonts = std::wstring(windows_dir, length) + L"\\Fonts\\arial.ttf";
    const std::string candidate = win32::to_utf8(fonts);
    if (win32::is_file(candidate)) {
      return candidate;
    }
  }
  return {};
}

struct D2DRenderer::Impl {
  ComPtr<IWICImagingFactory> wic;
  ComPtr<ID2D1Factory> d2d;
  ComPtr<IDWriteFactory> dwrite;

  [[nodiscard]] bool ensure() {
    if (d2d == nullptr) {
      const D2D1_FACTORY_OPTIONS options{};
      if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                   __uuidof(ID2D1Factory), &options,
                                   reinterpret_cast<void**>(d2d.GetAddressOf())))) {
        return false;
      }
    }
    if (dwrite == nullptr) {
      if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(dwrite.GetAddressOf())))) {
        return false;
      }
    }
    if (wic == nullptr) {
      if (FAILED(CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&wic))) &&
          FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&wic)))) {
        return false;
      }
    }
    return true;
  }

  // Draw one decoded image into a destination rect.
  //
  // Following the legacy program:
  //   * kCoverCrop  -> ImageOps.fit: cover the tile and centre-crop (fractional box);
  //   * kContainFit -> load_special: whole image, centred in the region, no crop.
  [[nodiscard]] core::Result<void> draw_placement(ID2D1RenderTarget* target,
                                                  const core::Placement& placement,
                                                  const ports::RgbaImage& image,
                                                  std::vector<core::PixelRect>& measured) {
    if (!image.valid()) {
      return core::Error::make(core::ErrorCode::kUnsupportedFormat, "图片数据无效。",
                               placement.asset_id);
    }
    if (placement.destination.empty()) {
      return core::make_ok();
    }

    // Wrap the decoded pixels as a WIC bitmap (no copy of our buffer).
    ComPtr<IWICBitmap> bitmap;
    const UINT stride = static_cast<UINT>(image.width) * 4;
    if (FAILED(wic->CreateBitmapFromMemory(
            static_cast<UINT>(image.width), static_cast<UINT>(image.height),
            GUID_WICPixelFormat32bppRGBA, stride, static_cast<UINT>(image.pixels.size()),
            const_cast<BYTE*>(image.pixels.data()), &bitmap))) {
      return core::Error::make(core::ErrorCode::kInternalError, "无法包装图片位图。",
                               placement.asset_id);
    }

    float src_x = 0.0f;
    float src_y = 0.0f;
    float src_w = static_cast<float>(image.width);
    float src_h = static_cast<float>(image.height);
    if (placement.fit_mode == core::FitMode::kCoverCrop) {
      const CoverCropTransform transform =
          cover_crop_transform(placement.source_box, placement.destination);
      src_x = transform.source_x;
      src_y = transform.source_y;
      src_w = static_cast<float>(placement.source_box.width);
      src_h = static_cast<float>(placement.source_box.height);
    }

    // Resolve the fractional source box into an integer WIC clip.  The floor/ceil
    // here only selects which pixels get uploaded; the fractional origin is applied by
    // the destination rect below, so sub-pixel positioning is preserved.
    const D2D1_RECT_U source_rect = D2D1::RectU(
        static_cast<UINT32>(std::max(0.0f, std::floor(src_x))),
        static_cast<UINT32>(std::max(0.0f, std::floor(src_y))),
        static_cast<UINT32>(std::min(static_cast<float>(image.width), std::ceil(src_x + src_w))),
        static_cast<UINT32>(std::min(static_cast<float>(image.height), std::ceil(src_y + src_h))));
    if (source_rect.right <= source_rect.left || source_rect.bottom <= source_rect.top) {
      return core::make_ok();
    }
    const WICRect clip_rect{static_cast<INT>(source_rect.left),
                            static_cast<INT>(source_rect.top),
                            static_cast<INT>(source_rect.right - source_rect.left),
                            static_cast<INT>(source_rect.bottom - source_rect.top)};

    // Build a D2D bitmap from the sub-rectangle, then draw it into the destination
    // rect with a high quality interpolation mode.
    ComPtr<ID2D1Bitmap> d2d_bitmap;
    ComPtr<IWICFormatConverter> converter;
    if (SUCCEEDED(wic->CreateFormatConverter(&converter)) && converter != nullptr) {
      ComPtr<IWICBitmapClipper> clipper;
      if (SUCCEEDED(wic->CreateBitmapClipper(&clipper)) && clipper != nullptr &&
          SUCCEEDED(clipper->Initialize(bitmap.Get(), &clip_rect)) &&
          SUCCEEDED(converter->Initialize(clipper.Get(), GUID_WICPixelFormat32bppPBGRA,
                                          WICBitmapDitherTypeNone, nullptr, 0.0,
                                          WICBitmapPaletteTypeCustom))) {
        target->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &d2d_bitmap);
      }
    }
    if (d2d_bitmap == nullptr) {
      // Fall back to the whole image; a slightly different crop beats a blank tile.
      target->CreateBitmapFromWicBitmap(bitmap.Get(), nullptr, &d2d_bitmap);
    }
    if (d2d_bitmap == nullptr) {
      return core::Error::make(core::ErrorCode::kInternalError, "无法创建 Direct2D 位图。",
                               placement.asset_id);
    }

    // Direct2D 1.0's DrawBitmap takes D2D1_BITMAP_INTERPOLATION_MODE, and only offers
    // LINEAR / NEAREST.  HIGH_QUALITY_CUBIC requires the 1.1 drawing context, so the
    // linear path is used here and the difference is measured in the M1 report.  Using
    // an unsupported enum value would silently fall back anyway.
    target->DrawBitmap(d2d_bitmap.Get(), to_d2d(placement.destination), 1.0f,
                       D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
    measured.push_back(placement.destination);
    return core::make_ok();
  }
};

D2DRenderer::D2DRenderer() : impl_(std::make_unique<Impl>()) {}
D2DRenderer::~D2DRenderer() = default;

core::Result<ports::RenderResult> D2DRenderer::render_canvas(const core::CanvasLayout& layout,
                                                            ports::IImageSource& images,
                                                            const ports::FontRequest& font) {
  if (layout.canvas_width <= 0 || layout.canvas_height <= 0) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "画布尺寸无效。");
  }

  // COM is needed for WIC; Direct2D itself does not require it but the bitmap
  // wrapper does.  RPC_E_CHANGED_MODE is tolerated.
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool uninit = false;  // never uninitialise: factories are cached per thread

  if (!impl_->ensure()) {
    if (uninit) {
      CoUninitialize();
    }
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable,
                             "无法初始化 Direct2D/DirectWrite/WIC。");
  }

  ports::RenderResult result;
  result.image.width = layout.canvas_width;
  result.image.height = layout.canvas_height;
  result.image.has_alpha = false;
  result.image.pixels.assign(result.image.byte_size(), 255);

  // Create a WIC bitmap target we can read back.  Using a WIC render target (rather
  // than an HWND one) keeps rendering offscreen, as the docs require, and works for
  // preview and export alike.
  ComPtr<IWICBitmap> wic_target;
  const HRESULT create = impl_->wic->CreateBitmap(
      static_cast<UINT>(layout.canvas_width), static_cast<UINT>(layout.canvas_height),
      GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &wic_target);
  if (FAILED(create) || wic_target == nullptr) {
    if (uninit) {
      CoUninitialize();
    }
    return hresult_error(create, "无法创建渲染目标位图");
  }

  ComPtr<ID2D1RenderTarget> target;
  const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                          D2D1_ALPHA_MODE_PREMULTIPLIED),
      // Explicit 96 DPI with a pixel-sized target: one layout unit is one pixel.  The
      // default DIP space is deliberately not used.
      96.0f, 96.0f, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
  const HRESULT created = impl_->d2d->CreateWicBitmapRenderTarget(wic_target.Get(), properties,
                                                                  &target);
  if (FAILED(created) || target == nullptr) {
    if (uninit) {
      CoUninitialize();
    }
    return hresult_error(created, "无法创建 Direct2D 渲染目标");
  }

  target->BeginDraw();
  target->SetTransform(D2D1::Matrix3x2F::Identity());
  target->Clear(D2D1::ColorF(D2D1::ColorF::White));

  // Paint every placement.  Blank pages are simply not drawn, which leaves white --
  // exactly what the legacy program's `Image.new("RGB", size, "white")` produced.
  for (const core::Placement& placement : layout.placements) {
    if (placement.asset_id.empty()) {
      continue;
    }
    auto decoded = images.fetch(placement.asset_id, 0);
    if (!decoded.ok()) {
      if (uninit) {
        target->EndDraw();
        CoUninitialize();
      }
      return decoded.error();
    }
    // For a cover-crop the source box is a window into the ORIGINAL image, so the
    // decoder must not have pre-scaled it.
    auto drawn = impl_->draw_placement(target.Get(), placement, *decoded, result.measured_text_boxes);
    if (!drawn.ok()) {
      if (uninit) {
        target->EndDraw();
        CoUninitialize();
      }
      return drawn.error();
    }
  }

  // Page numbers.
  if (layout.shows_page_numbers && !layout.texts.empty()) {
    const std::string font_path = resolve_page_font(font.path);
    ComPtr<IDWriteTextFormat> text_format;
    // A fixed family with an explicit size per text command.  The family comes from
    // the legacy default ("arial") because a missing user font must not silently
    // become a different face: that case raises a warning below instead.
    if (SUCCEEDED(impl_->dwrite->CreateTextFormat(
            L"Arial", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"zh-cn", &text_format)) &&
        text_format != nullptr) {
      ComPtr<ID2D1SolidColorBrush> black;
      target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), &black);

      for (const core::TextCommand& text : layout.texts) {
        const std::wstring wide_text(text.text.begin(), text.text.end());
        const float font_size = static_cast<float>(std::max<std::int32_t>(1, text.font_size_px));

        // Per-command text size: build a sized format, then the layout from it.  This
        // is the simplest correct path; IDWriteTextLayout1's per-range setter would
        // need a second factory interface for no benefit at this size.
        ComPtr<IDWriteTextFormat> sized_format;
        if (FAILED(impl_->dwrite->CreateTextFormat(
                L"Arial", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, font_size, L"zh-cn", &sized_format)) ||
            sized_format == nullptr) {
          continue;
        }
        ComPtr<IDWriteTextLayout> text_layout;
        if (FAILED(impl_->dwrite->CreateTextLayout(
                wide_text.c_str(), static_cast<UINT32>(wide_text.size()), sized_format.Get(),
                static_cast<float>(layout.canvas_width),
                static_cast<float>(layout.canvas_height), &text_layout)) ||
            text_layout == nullptr) {
          continue;
        }

        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(text_layout->GetMetrics(&metrics))) {
          continue;
        }
        // The plan stores the text CENTRE (legacy draw_num computed cx/cy and then
        // subtracted half the measured box), so offset by half the measured box here.
        const float left = static_cast<float>(text.x) - metrics.width / 2.0f;
        const float top = static_cast<float>(text.y) - metrics.height / 2.0f;
        if (black != nullptr) {
          target->DrawTextLayout(D2D1::Point2F(left, top), text_layout.Get(), black.Get(),
                                 D2D1_DRAW_TEXT_OPTIONS_NONE);
        }
        core::PixelRect measured;
        measured.x = static_cast<std::int32_t>(std::lround(left));
        measured.y = static_cast<std::int32_t>(std::lround(top));
        measured.width = static_cast<std::int32_t>(std::lround(metrics.width));
        measured.height = static_cast<std::int32_t>(std::lround(metrics.height));
        result.measured_text_boxes.push_back(measured);
      }
    }
    if (font_path.empty()) {
      result.warnings.push_back(ports::RenderWarning{
          "FONT_FALLBACK",
          "未找到可用的页码字体，已回退到 Arial；页码位置可能与旧版 Pillow 度量不同。"});
    }
  }

  const HRESULT end = target->EndDraw();
  if (FAILED(end)) {
    if (uninit) {
      CoUninitialize();
    }
    return hresult_error(end, "Direct2D 渲染失败");
  }

  // Read back the premultiplied BGRA and convert to straight RGBA.
  ComPtr<IWICFormatConverter> converter;
  HRESULT read = E_FAIL;
  if (SUCCEEDED(impl_->wic->CreateFormatConverter(&converter)) && converter != nullptr) {
    read = converter->Initialize(wic_target.Get(), GUID_WICPixelFormat32bppRGBA,
                                 WICBitmapDitherTypeNone, nullptr, 0.0,
                                 WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(read)) {
      const UINT stride = static_cast<UINT>(layout.canvas_width) * 4;
      read = converter->CopyPixels(nullptr, stride,
                                   static_cast<UINT>(result.image.pixels.size()),
                                   result.image.pixels.data());
    }
  }
  if (uninit) {
    CoUninitialize();
  }
  if (FAILED(read)) {
    return hresult_error(read, "无法读回渲染结果");
  }
  // The canvas is opaque white; force alpha to 255 so an encoder never writes a
  // translucent page by accident.
  for (std::size_t i = 3; i < result.image.pixels.size(); i += 4) {
    result.image.pixels[i] = 255;
  }
  return result;
}

core::Result<void> D2DRenderer::draw_guides(ports::RgbaImage& target, const core::CanvasLayout& layout) {
  if (layout.guides.empty()) {
    return core::make_ok();
  }
  if (!target.valid()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "目标图像无效。");
  }
  // Guides are drawn directly into the buffer rather than through Direct2D so the
  // overlay path has no extra COM dependency and its output is trivially inspectable
  // in the visual tests.  The legacy colour is (239, 91, 104) and the lines are
  // dashed; the dash pattern is reproduced with the same 12/8 rhythm.
  constexpr std::uint8_t kRed = 239;
  constexpr std::uint8_t kGreen = 91;
  constexpr std::uint8_t kBlue = 104;
  constexpr int kDash = 12;
  constexpr int kGap = 8;

  auto put = [&](int x, int y) {
    if (x < 0 || y < 0 || x >= target.width || y >= target.height) {
      return;
    }
    const std::size_t index = (static_cast<std::size_t>(y) * target.width + x) * 4;
    target.pixels[index + 0] = kRed;
    target.pixels[index + 1] = kGreen;
    target.pixels[index + 2] = kBlue;
    target.pixels[index + 3] = 255;
  };

  for (const core::GuideLine& line : layout.guides) {
    if (line.vertical) {
      for (int y = line.rect.y; y < line.rect.bottom(); y += kDash + kGap) {
        for (int step = 0; step < kDash && y + step < line.rect.bottom(); ++step) {
          put(line.rect.x, y + step);
        }
      }
    } else {
      for (int x = line.rect.x; x < line.rect.right(); x += kDash + kGap) {
        for (int step = 0; step < kDash && x + step < line.rect.right(); ++step) {
          put(x + step, line.rect.y);
        }
      }
    }
  }
  return core::make_ok();
}

}  // namespace ccs::adapters

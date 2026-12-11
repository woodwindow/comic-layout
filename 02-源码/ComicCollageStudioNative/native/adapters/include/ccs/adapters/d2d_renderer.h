// Direct2D/DirectWrite renderer.
//
// Two rules from the development docs drive this implementation:
//
//   1. Geometry is in OUTPUT PIXELS.  Direct2D's default is a 96-DPI logical space,
//      so a target bitmap is given a pixel-space transform (0,0)-(width,height) via
//      ID2D1RenderTarget::SetDpi(96,96) plus an explicit identity transform on a
//      bitmap sized in pixels.  Getting this wrong scales the legacy geometry twice
//      and is invisible on a 96-DPI monitor, so the DPI is set explicitly.
//
//   2. Crop-crop uses the FRACTIONAL source box.  Pillow's ImageOps.fit hands resize a
//      float box and samples output pixel centres through it; rounding the box moves
//      the sampled window by up to one pixel.  The renderer therefore maps a
//      destination rect to a source rect in *source* float coordinates rather than
//      cropping to integers first.
#ifndef CCS_ADAPTERS_D2D_RENDERER_H_
#define CCS_ADAPTERS_D2D_RENDERER_H_

#include <memory>
#include <string>

#include "ccs/ports/renderer.h"

namespace ccs::adapters {

class D2DRenderer final : public ports::IRenderer {
 public:
  D2DRenderer();
  ~D2DRenderer() override;

  D2DRenderer(const D2DRenderer&) = delete;
  D2DRenderer& operator=(const D2DRenderer&) = delete;

  [[nodiscard]] core::Result<ports::RenderResult> render_canvas(
      const core::CanvasLayout& layout, ports::IImageSource& images,
      const ports::FontRequest& font) override;

  [[nodiscard]] core::Result<void> draw_guides(ports::RgbaImage& target,
                                               const core::CanvasLayout& layout) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Resolve the page-number font, reproducing the legacy chain:
//   explicit path -> "<path>.ttf" -> "arial" -> Pillow's built-in bitmap font.
// Returns empty when nothing usable was found, and the caller emits a warning rather
// than silently drawing nothing.
[[nodiscard]] std::string resolve_page_font(const std::string& requested_path);

}  // namespace ccs::adapters

#endif  // CCS_ADAPTERS_D2D_RENDERER_H_

// Renderer port.
//
// Turns an immutable CanvasLayout into pixels.  The core produces the geometry; the
// renderer only rasterises it.  This split is what lets preview and export consume
// the exact same plan (a requirement in the development docs) while still rendering
// at different resolutions.
#ifndef CCS_PORTS_RENDERER_H_
#define CCS_PORTS_RENDERER_H_

#include <cstdint>
#include <string>
#include <vector>

#include "ccs/core/layout.h"
#include "ccs/core/result.h"
#include "ccs/ports/image_decode.h"

namespace ccs::ports {

// Supplies decoded pixels to the renderer.  Separated from the decoder so the
// renderer can be tested with synthetic bitmaps and so the application can insert a
// cache between them.
class IImageSource {
 public:
  virtual ~IImageSource() = default;

  // Decode one asset at (optionally) reduced resolution.  Implementations may cache.
  [[nodiscard]] virtual core::Result<RgbaImage> fetch(const std::string& asset_id,
                                                     std::int32_t max_dimension) = 0;
};

// Font selection for page numbers.
struct FontRequest {
  // Absolute path to a .ttf/.otf/.ttc, or empty to use the resolved default.
  std::string path;
  std::int32_t size_px = 0;
};

// Reported when the renderer cannot honour the requested geometry exactly.  The
// docs require font-metric differences to be surfaced rather than silently applied,
// because a shifted page number is a visible defect in a print run.
struct RenderWarning {
  std::string code;
  std::string message;
};

struct RenderResult {
  RgbaImage image;
  std::vector<RenderWarning> warnings;
  // Measured text bounding boxes, for the metric comparison report.
  std::vector<core::PixelRect> measured_text_boxes;
};

// The renderer.
//
// Coordinates in CanvasLayout are OUTPUT PIXELS, never DIPs.  Implementations must
// configure their drawing context so that one layout unit equals one pixel at the
// layout's canvas size; Direct2D's default 96-DPI logical space must not be used,
// or the legacy geometry is scaled twice (a failure mode the docs call out).
class IRenderer {
 public:
  virtual ~IRenderer() = default;

  // Draw a white canvas and place every non-blank page per the layout.
  [[nodiscard]] virtual core::Result<RenderResult> render_canvas(const core::CanvasLayout& layout,
                                                                IImageSource& images,
                                                                const FontRequest& font) = 0;

  // Draw the guide overlay onto an already rendered image.  Preview only.
  [[nodiscard]] virtual core::Result<void> draw_guides(RgbaImage& target,
                                                       const core::CanvasLayout& layout) = 0;
};

}  // namespace ccs::ports

#endif  // CCS_PORTS_RENDERER_H_

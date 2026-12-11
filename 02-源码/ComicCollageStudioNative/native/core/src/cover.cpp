#include "ccs/core/cover.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

#include "ccs/core/layout.h"
#include "ccs/core/py_numeric.h"

namespace ccs::core {
namespace {

constexpr std::int32_t kCropMarkOffset = 1;  // legacy `off = 1`

ContainFit contain_into(const CoverImageSize& image, const PixelRect& region) {
  // Legacy _resize_contain: scale to fit, centre inside the target.  The legacy
  // function returns a fully transparent region-sized image with the scaled source
  // centred in it; reproducing the fit (not the transparent buffer) is what the
  // planner needs, and the renderer supplies the background.
  const auto fit = contain_fit(image.width, image.height, region, "center", "center");
  if (!fit.ok()) {
    ContainFit fallback;
    fallback.width = region.width;
    fallback.height = region.height;
    fallback.x = region.x;
    fallback.y = region.y;
    return fallback;
  }
  return *fit;
}

void add_dashed_h(std::vector<CropMarkLine>& out, std::int32_t x1, std::int32_t x2,
                  std::int32_t y) {
  CropMarkLine line;
  line.x1 = x1;
  line.y1 = y;
  line.x2 = x2;
  line.y2 = y;
  out.push_back(line);
}

void add_dashed_v(std::vector<CropMarkLine>& out, std::int32_t x, std::int32_t y1,
                  std::int32_t y2) {
  CropMarkLine line;
  line.x1 = x;
  line.y1 = y1;
  line.x2 = x;
  line.y2 = y2;
  out.push_back(line);
}

// Legacy _paste_canvas_window: copy only the intersecting part.
PasteWindow make_window(std::size_t composite_index, std::int32_t composite_w,
                        std::int32_t composite_h, std::int32_t canvas_w, std::int32_t canvas_h,
                        std::int32_t offset_x, std::int32_t offset_y) {
  PasteWindow window;
  window.composite_index = composite_index;
  window.offset_x = offset_x;
  window.offset_y = offset_y;

  const std::int32_t left = std::max<std::int32_t>(0, offset_x);
  const std::int32_t top = std::max<std::int32_t>(0, offset_y);
  const std::int32_t right = std::min<std::int32_t>(canvas_w, offset_x + composite_w);
  const std::int32_t bottom = std::min<std::int32_t>(canvas_h, offset_y + composite_h);

  if (right <= left || bottom <= top) {
    // Nothing visible: the legacy code returns without pasting anything.
    window.visible = PixelRect{};
    window.source = PixelRect{};
    return window;
  }

  window.visible = PixelRect{left, top, right - left, bottom - top};
  window.source = PixelRect{left - offset_x, top - offset_y, right - left, bottom - top};
  return window;
}

// Crop marks for one paste window.  Crop marks ARE painted into the canvas output
// (unlike guides), so parts outside the canvas are simply clipped by the renderer.
std::vector<CropMarkLine> make_crop_marks(const PasteWindow& window, std::int32_t composite_w,
                                          std::int32_t composite_h, bool hide_horizontal) {
  std::vector<CropMarkLine> marks;
  const std::int32_t x0 = window.offset_x - kCropMarkOffset;
  const std::int32_t y0 = window.offset_y - kCropMarkOffset;
  const std::int32_t x1 = window.offset_x + composite_w + kCropMarkOffset;
  const std::int32_t y1 = window.offset_y + composite_h + kCropMarkOffset;

  if (!hide_horizontal) {
    add_dashed_h(marks, x0, x1, y0);  // above the composite
    add_dashed_h(marks, x0, x1, y1);  // below the composite
  }
  add_dashed_v(marks, x0, y0, y1);  // left edge
  add_dashed_v(marks, x1, y0, y1);  // right edge
  return marks;
}

// Build one cover placement for a region, contain-fitting the image when present.
CoverPlacement make_placement(CoverRegion slot, const PixelRect& target,
                              const CoverImageSize* image) {
  CoverPlacement placement;
  placement.slot = slot;
  placement.target = target;
  if (image == nullptr || !image->present || image->width <= 0 || image->height <= 0) {
    placement.background_only = true;
    placement.fitted = target;
    return placement;
  }
  const ContainFit fit = contain_into(*image, target);
  placement.background_only = false;
  placement.fitted = PixelRect{fit.x, fit.y, fit.width, fit.height};
  return placement;
}

}  // namespace

const char* cover_region_key(CoverRegion region) noexcept {
  switch (region) {
    case CoverRegion::kLeftFlap:
      return "left_flap";
    case CoverRegion::kLeftCover:
      return "left_cover";
    case CoverRegion::kSpine:
      return "spine";
    case CoverRegion::kRightCover:
      return "right_cover";
    case CoverRegion::kRightFlap:
      return "right_flap";
  }
  return "left_cover";
}

std::uint32_t parse_color_rgb(const std::string& text) noexcept {
  if (text.size() != 7 || text[0] != '#') {
    return 0xCCCCCC;  // legacy default
  }
  std::uint32_t value = 0;
  for (std::size_t i = 1; i < 7; ++i) {
    const char c = text[i];
    std::uint32_t digit = 0;
    if (c >= '0' && c <= '9') {
      digit = static_cast<std::uint32_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<std::uint32_t>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<std::uint32_t>(c - 'A' + 10);
    } else {
      return 0xCCCCCC;
    }
    value = (value << 4) | digit;
  }
  return value;
}

std::string cover_sizes_text(const CoverPixelGeometry& pixels) {
  // Exact legacy format from CoverPage.export_sizes.
  char buffer[512];
  std::snprintf(buffer, sizeof(buffer),
                "勒口：%dpx × %dpx\n封面：%dpx × %dpx\n书脊：%dpx × %dpx\n画布：%dpx × %dpx\n",
                pixels.flap_w_px, pixels.total_h_px, pixels.cover_w_px, pixels.total_h_px,
                pixels.spine_w_px, pixels.total_h_px, pixels.canvas_w_px, pixels.canvas_h_px);
  return std::string(buffer);
}

Result<CoverPlan> plan_cover(const CoverSettings& settings,
                             const std::vector<CoverImageSize>& images) {
  const auto geometry = compute_cover_geometry(settings.book_paper, settings.book_landscape,
                                               settings.show_flap, settings.spine_width_mm);
  if (!geometry.has_value()) {
    return Error::make(ErrorCode::kInvalidArgument, "书脊宽度无效。");
  }
  const auto pixels = compute_cover_pixels(settings.canvas_paper, settings.book_paper,
                                           settings.book_landscape, settings.show_flap,
                                           settings.spine_width_mm, settings.dpi);
  if (!pixels.has_value()) {
    return Error::make(ErrorCode::kInvalidArgument, "封面尺寸计算失败。");
  }

  CoverPlan plan;
  plan.pixels = *pixels;
  plan.geometry_mm = *geometry;

  auto find_image = [&](CoverRegion region) -> const CoverImageSize* {
    for (const CoverImageSize& image : images) {
      if (image.region == region) {
        return &image;
      }
    }
    return nullptr;
  };

  const std::uint32_t spine_rgb = parse_color_rgb(settings.spine_color);
  const CoverImageSize* spine_image = find_image(CoverRegion::kSpine);
  const bool has_spine_image =
      spine_image != nullptr && spine_image->present && spine_image->width > 0 &&
      spine_image->height > 0;

  const std::int32_t flap_w = settings.show_flap ? pixels->flap_w_px : 0;
  const std::int32_t cover_w = pixels->cover_w_px;
  const std::int32_t spine_w = pixels->spine_w_px;
  const std::int32_t total_h = pixels->total_h_px;
  const std::int32_t canvas_w = pixels->canvas_w_px;
  const std::int32_t canvas_h = pixels->canvas_h_px;

  if (settings.mode == CoverMode::kNormal) {
    // ---- flat unfold: left flap | left cover | spine | right cover | right flap
    CoverComposite composite;
    composite.width = pixels->total_w_px;
    composite.height = total_h;
    composite.spine_color_rgb = spine_rgb;
    composite.draws_spine_color = !has_spine_image;

    const std::int32_t flap_left_x = 0;
    const std::int32_t cover_left_x = flap_left_x + flap_w;
    const std::int32_t spine_x = cover_left_x + cover_w;
    const std::int32_t cover_right_x = spine_x + spine_w;
    const std::int32_t flap_right_x = cover_right_x + cover_w;

    if (settings.show_flap) {
      composite.placements.push_back(make_placement(
          CoverRegion::kLeftFlap, PixelRect{flap_left_x, 0, flap_w, total_h},
          find_image(CoverRegion::kLeftFlap)));
    }
    composite.placements.push_back(make_placement(
        CoverRegion::kLeftCover, PixelRect{cover_left_x, 0, cover_w, total_h},
        find_image(CoverRegion::kLeftCover)));
    if (spine_w > 0) {
      composite.placements.push_back(
          make_placement(CoverRegion::kSpine, PixelRect{spine_x, 0, spine_w, total_h},
                         find_image(CoverRegion::kSpine)));
    }
    composite.placements.push_back(make_placement(
        CoverRegion::kRightCover, PixelRect{cover_right_x, 0, cover_w, total_h},
        find_image(CoverRegion::kRightCover)));
    if (settings.show_flap) {
      composite.placements.push_back(make_placement(
          CoverRegion::kRightFlap, PixelRect{flap_right_x, 0, flap_w, total_h},
          find_image(CoverRegion::kRightFlap)));
    }

    plan.composites.push_back(std::move(composite));

    // ---- canvas window: the unfold is centred and clipped, never scaled
    const auto offset_x = static_cast<std::int32_t>(py_floor_div(
        static_cast<std::int64_t>(canvas_w) - pixels->total_w_px, 2));
    const auto offset_y = static_cast<std::int32_t>(
        py_floor_div(static_cast<std::int64_t>(canvas_h) - total_h, 2));

    CoverPage page;
    page.canvas_width = canvas_w;
    page.canvas_height = canvas_h;
    page.windows.push_back(
        make_window(0, pixels->total_w_px, total_h, canvas_w, canvas_h, offset_x, offset_y));
    plan.pages.push_back(std::move(page));

    if (settings.show_guides) {
      auto add_v = [&](std::int32_t x) { add_dashed_v(plan.guide_lines, x, 0, canvas_h); };
      auto add_h = [&](std::int32_t y) { add_dashed_h(plan.guide_lines, 0, canvas_w, y); };
      add_v(offset_x);
      if (settings.show_flap) {
        add_v(offset_x + pixels->flap_w_px);
      }
      add_v(offset_x + flap_w + cover_w);
      add_v(offset_x + flap_w + cover_w + spine_w);
      if (settings.show_flap) {
        add_v(offset_x + flap_w + cover_w + spine_w + cover_w);
      }
      add_v(offset_x + pixels->total_w_px);
      add_h(offset_y);
      add_h(offset_y + total_h);
    }

    char buffer[512];
    std::snprintf(buffer, sizeof(buffer),
                  "画布尺寸：%.1f × %.1f mm\n封面展开图：%.1f × %.1f mm\n封面宽: %.1f mm\n"
                  "勒口宽: %.1f mm\n书脊宽: %.1f mm",
                  pixels->canvas_w_mm, pixels->canvas_h_mm, geometry->total_width_mm,
                  geometry->total_height_mm, geometry->cover_width_mm, geometry->flap_width_mm,
                  geometry->spine_width_mm);
    plan.info_text = buffer;
  } else {
    // ---- puzzle mode: left combination (flap+cover+spine), right (spine+cover+flap)
    CoverComposite left;
    left.width = flap_w + cover_w + spine_w;
    left.height = total_h;
    left.spine_color_rgb = spine_rgb;
    left.draws_spine_color = !has_spine_image;

    const std::int32_t l_flap_x = 0;
    const std::int32_t l_cover_x = settings.show_flap ? l_flap_x + flap_w : 0;
    const std::int32_t l_spine_x = l_cover_x + cover_w;

    if (settings.show_flap) {
      left.placements.push_back(make_placement(
          CoverRegion::kLeftFlap, PixelRect{l_flap_x, 0, flap_w, total_h},
          find_image(CoverRegion::kLeftFlap)));
    }
    left.placements.push_back(make_placement(
        CoverRegion::kLeftCover, PixelRect{l_cover_x, 0, cover_w, total_h},
        find_image(CoverRegion::kLeftCover)));
    if (spine_w > 0) {
      left.placements.push_back(
          make_placement(CoverRegion::kSpine, PixelRect{l_spine_x, 0, spine_w, total_h},
                         find_image(CoverRegion::kSpine)));
    }

    CoverComposite right;
    right.width = spine_w + cover_w + flap_w;
    right.height = total_h;
    right.spine_color_rgb = spine_rgb;
    right.draws_spine_color = !has_spine_image;

    const std::int32_t r_spine_x = 0;
    const std::int32_t r_cover_x = r_spine_x + spine_w;
    const std::int32_t r_flap_x = r_cover_x + cover_w;

    if (spine_w > 0) {
      right.placements.push_back(
          make_placement(CoverRegion::kSpine, PixelRect{r_spine_x, 0, spine_w, total_h},
                         find_image(CoverRegion::kSpine)));
    }
    right.placements.push_back(make_placement(
        CoverRegion::kRightCover, PixelRect{r_cover_x, 0, cover_w, total_h},
        find_image(CoverRegion::kRightCover)));
    if (settings.show_flap) {
      right.placements.push_back(make_placement(
          CoverRegion::kRightFlap, PixelRect{r_flap_x, 0, flap_w, total_h},
          find_image(CoverRegion::kRightFlap)));
    }

    const std::int32_t left_w = left.width;
    const std::int32_t right_w = right.width;

    if (settings.double_export) {
      // Two independent canvases, each centring its own combination.
      const auto lx = static_cast<std::int32_t>(py_floor_div(
          static_cast<std::int64_t>(canvas_w) - left_w, 2));
      const auto ly = static_cast<std::int32_t>(py_floor_div(
          static_cast<std::int64_t>(canvas_h) - total_h, 2));
      const auto rx = static_cast<std::int32_t>(py_floor_div(
          static_cast<std::int64_t>(canvas_w) - right_w, 2));

      plan.composites.push_back(std::move(left));
      plan.composites.push_back(std::move(right));

      CoverPage left_page;
      left_page.canvas_width = canvas_w;
      left_page.canvas_height = canvas_h;
      left_page.windows.push_back(make_window(0, left_w, total_h, canvas_w, canvas_h, lx, ly));
      plan.pages.push_back(std::move(left_page));

      CoverPage right_page;
      right_page.canvas_width = canvas_w;
      right_page.canvas_height = canvas_h;
      right_page.windows.push_back(make_window(1, right_w, total_h, canvas_w, canvas_h, rx, ly));
      plan.pages.push_back(std::move(right_page));

      if (settings.show_guides) {
        auto add_v = [&](std::int32_t x, std::int32_t y0, std::int32_t y1) {
          add_dashed_v(plan.guide_lines, x, y0, y1);
        };
        auto add_h = [&](std::int32_t y, std::int32_t x0, std::int32_t x1) {
          add_dashed_h(plan.guide_lines, x0, x1, y);
        };
        add_v(lx, ly, ly + total_h);
        add_v(lx + left_w, ly, ly + total_h);
        add_h(ly, lx, lx + left_w);
        add_h(ly + total_h, lx, lx + left_w);
        add_v(rx, ly, ly + total_h);
        add_v(rx + right_w, ly, ly + total_h);
        add_h(ly, rx, rx + right_w);
        add_h(ly + total_h, rx, rx + right_w);
      }

      const std::int32_t one_mm_px = std::max<std::int32_t>(1, mm_to_px(1.0, settings.dpi));
      char buffer[512];
      std::snprintf(
          buffer, sizeof(buffer),
          "双页导出模式\n画布尺寸：%.1f × %.1f mm\n左图宽 %.1f mm，右图宽 %.1f mm\n高度：%.1f mm\n"
          "封面宽: %.1f mm\n勒口宽: %.1f mm\n书脊宽: %.1f mm",
          pixels->canvas_w_mm, pixels->canvas_h_mm,
          static_cast<double>(left_w) / one_mm_px, static_cast<double>(right_w) / one_mm_px,
          geometry->total_height_mm, geometry->cover_width_mm, geometry->flap_width_mm,
          geometry->spine_width_mm);
      plan.info_text = buffer;
    } else {
      // ONE canvas showing the left combination on top and the right below.
      const auto left_offset_x = static_cast<std::int32_t>(py_floor_div(
          static_cast<std::int64_t>(canvas_w) - left_w, 2));
      const std::int32_t left_offset_y = 0;
      const auto right_offset_x = static_cast<std::int32_t>(py_floor_div(
          static_cast<std::int64_t>(canvas_w) - right_w, 2));
      const std::int32_t right_offset_y = canvas_h - total_h;

      plan.composites.push_back(std::move(left));
      plan.composites.push_back(std::move(right));

      CoverPage page;
      page.canvas_width = canvas_w;
      page.canvas_height = canvas_h;
      page.windows.push_back(make_window(0, left_w, total_h, canvas_w, canvas_h, left_offset_x,
                                         left_offset_y));
      page.windows.push_back(make_window(1, right_w, total_h, canvas_w, canvas_h, right_offset_x,
                                         right_offset_y));
      plan.pages.push_back(std::move(page));

      if (settings.show_guides) {
        auto add_v = [&](std::int32_t x) { add_dashed_v(plan.guide_lines, x, 0, canvas_h); };
        auto add_h = [&](std::int32_t y) { add_dashed_h(plan.guide_lines, 0, canvas_w, y); };
        add_v(left_offset_x);
        add_v(left_offset_x + left_w);
        add_v(right_offset_x);
        add_v(right_offset_x + right_w);
        add_h(0);
        add_h(total_h);
        add_h(canvas_h - total_h);
        add_h(canvas_h);
      }

      const std::int32_t one_mm_px = std::max<std::int32_t>(1, mm_to_px(1.0, settings.dpi));
      char buffer[512];
      std::snprintf(buffer, sizeof(buffer),
                    "画布尺寸：%.1f × %.1f mm\n拼贴模式：左图宽 %.1f mm，右图宽 %.1f mm\n"
                    "高度：%.1f mm\n封面宽: %.1f mm\n勒口宽: %.1f mm\n书脊宽: %.1f mm",
                    pixels->canvas_w_mm, pixels->canvas_h_mm,
                    static_cast<double>(plan.composites[0].width) / one_mm_px,
                    static_cast<double>(plan.composites[1].width) / one_mm_px,
                    geometry->total_height_mm, geometry->cover_width_mm,
                    geometry->flap_width_mm, geometry->spine_width_mm);
      plan.info_text = buffer;
    }
  }

  // Crop marks are painted into the canvas, so they are computed once every page
  // window exists.  Guides stay separate: they are a preview overlay only.
  if (settings.crop_marks) {
    plan.page_crop_marks.reserve(plan.pages.size());
    for (const CoverPage& page : plan.pages) {
      std::vector<CropMarkLine> marks;
      for (const PasteWindow& window : page.windows) {
        if (window.composite_index >= plan.composites.size()) {
          continue;
        }
        const CoverComposite& composite = plan.composites[window.composite_index];
        const std::vector<CropMarkLine> window_marks =
            make_crop_marks(window, composite.width, composite.height,
                            settings.hide_horizontal_crop_marks);
        marks.insert(marks.end(), window_marks.begin(), window_marks.end());
      }
      plan.page_crop_marks.push_back(std::move(marks));
    }
  }

  return plan;
}

}  // namespace ccs::core

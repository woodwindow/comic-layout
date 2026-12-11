#include "ccs/core/layout.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "ccs/core/paper.h"
#include "ccs/core/py_numeric.h"

namespace ccs::core {
namespace {

// The legacy base canvas width used for every parameter scaling.
constexpr std::int32_t kLegacyBaseWidth = 3508;

// Legacy is_special(): "_" in os.path.basename(item).
bool is_special_name(const std::string& asset_id) {
  const auto slash = asset_id.find_last_of("/\\");
  const std::string base = slash == std::string::npos ? asset_id : asset_id.substr(slash + 1);
  return base.find('_') != std::string::npos;
}

std::int32_t scale_and_truncate(std::int32_t value, double scale) {
  // Legacy: int(settings.margin * scale) -- truncation toward zero, not rounding.
  return static_cast<std::int32_t>(py_int_trunc(static_cast<double>(value) * scale));
}

}  // namespace

Result<SourceBox> cover_crop_box(double source_width, double source_height, double target_width,
                                double target_height) {
  if (!(source_width > 0.0) || !(source_height > 0.0) || !(target_width > 0.0) ||
      !(target_height > 0.0)) {
    return Error::make(ErrorCode::kInvalidArgument, "图片或目标区域尺寸无效。");
  }

  // Port of Pillow ImageOps.fit with bleed=0 and centering=(0.5, 0.5).  The legacy
  // program calls exactly:
  //     ImageOps.fit(img, (tile_w, tile_h), Image.Resampling.LANCZOS, centering=(0.5, 0.5))
  //
  // fit derives a *crop box in source coordinates* matching the target aspect
  // ratio and hands it to resize, which samples output pixel centres through that
  // box.  The box is never rounded: measured against Pillow 12.3, a 1000x1000
  // source cropped to 1168x1682 samples from x = 152.79..., i.e. its first output
  // pixel reads source column 153 -- a rounded box would read 152.  Preserving the
  // fractional edges is therefore required for a pixel-exact port.
  const double live_ratio = source_width / source_height;
  const double output_ratio = target_width / target_height;

  double crop_width = 0.0;
  double crop_height = 0.0;
  if (live_ratio == output_ratio) {
    crop_width = source_width;
    crop_height = source_height;
  } else if (live_ratio >= output_ratio) {
    // Source is wider than needed: crop the sides.
    crop_width = output_ratio * source_height;
    crop_height = source_height;
  } else {
    // Source is taller than needed: crop top and bottom.
    crop_width = source_width;
    crop_height = source_width / output_ratio;
  }

  SourceBox box;
  box.x = (source_width - crop_width) * 0.5;
  box.y = (source_height - crop_height) * 0.5;
  box.width = crop_width;
  box.height = crop_height;

  // A degenerate aspect ratio (e.g. an extremely thin strip) could round the box
  // away; fall back to the whole image so the renderer always has a valid region.
  if (!(box.width > 0.0) || !(box.height > 0.0)) {
    box = SourceBox{0.0, 0.0, source_width, source_height};
  }
  return box;
}

Result<ContainFit> contain_fit(std::int32_t source_width, std::int32_t source_height,
                              const PixelRect& region, const char* halign, const char* valign) {
  if (source_width <= 0 || source_height <= 0 || region.width <= 0 || region.height <= 0) {
    return Error::make(ErrorCode::kInvalidArgument, "图片或区域尺寸无效。",
                       "source=" + std::to_string(source_width) + "x" +
                           std::to_string(source_height) + "; region=" +
                           std::to_string(region.width) + "x" + std::to_string(region.height));
  }

  // Legacy load_special:
  //     scale_ratio = min(region_w / img_w, region_h / img_h)
  //     new_w = int(img_w * scale_ratio); new_h = int(img_h * scale_ratio)
  const double ratio = std::min(static_cast<double>(region.width) / source_width,
                               static_cast<double>(region.height) / source_height);
  ContainFit fit;
  fit.width = std::max<std::int32_t>(1, static_cast<std::int32_t>(py_int_trunc(source_width * ratio)));
  fit.height = std::max<std::int32_t>(1, static_cast<std::int32_t>(py_int_trunc(source_height * ratio)));

  const std::string horizontal = halign != nullptr ? halign : "center";
  const std::string vertical = valign != nullptr ? valign : "center";

  if (horizontal == "left") {
    fit.x = region.x;
  } else if (horizontal == "right") {
    fit.x = region.right() - fit.width;
  } else {
    // Legacy: region_x0 + (region_w - new_w) // 2 -- floor division.
    fit.x = region.x + static_cast<std::int32_t>(py_floor_div(
                           static_cast<std::int64_t>(region.width) - fit.width, 2));
  }

  if (vertical == "top") {
    fit.y = region.y;
  } else if (vertical == "bottom") {
    fit.y = region.bottom() - fit.height;
  } else {
    fit.y = region.y + static_cast<std::int32_t>(py_floor_div(
                           static_cast<std::int64_t>(region.height) - fit.height, 2));
  }
  return fit;
}

PixelSize imposition_canvas_px(const CollageRecipe& recipe) {
  return collage_canvas_px(recipe.paper, recipe.orientation == Orientation::kLandscape);
}

Result<CanvasLayout> plan_canvas(const CanvasEntry& entry, const CollageRecipe& recipe_in,
                                const std::vector<AssetSize>& asset_sizes, std::int32_t render_width,
                                std::int32_t render_height) {
  const CollageRecipe recipe = normalise(recipe_in);
  const std::int32_t slug = pages_per_canvas(recipe.orientation);
  if (static_cast<std::int32_t>(entry.pages.size()) != slug) {
    return Error::make(ErrorCode::kInvalidArgument, "画布页数与方向不一致。",
                       "pages=" + std::to_string(entry.pages.size()) +
                           "; expected=" + std::to_string(slug));
  }

  // The fixed 300-DPI canvas is the legacy geometry anchor.  A preview may ask for
  // a smaller render, in which case the whole geometry is scaled by the same ratio
  // the legacy preview worker used (dpi_override / 300).
  const PixelSize reference = imposition_canvas_px(recipe);
  const bool corrected = recipe.imposition_version == ImpositionVersion::kCorrected;

  CanvasLayout layout;
  layout.reference_width = reference.width;
  layout.reference_height = reference.height;

  if (render_width > 0 && render_height > 0) {
    layout.canvas_width = render_width;
    layout.canvas_height = render_height;
  } else {
    layout.canvas_width = reference.width;
    layout.canvas_height = reference.height;
  }

  // scale = canvas_width / 3508, then int() truncation -- exactly _get_scale_factor
  // plus the int() calls in generate_image.
  const double scale = static_cast<double>(layout.canvas_width) / kLegacyBaseWidth;
  layout.margin_px = scale_and_truncate(recipe.margin, scale);
  layout.spacing_px = scale_and_truncate(recipe.spacing, scale);
  layout.font_size_px = scale_and_truncate(recipe.page_font_size, scale);
  layout.offset_x_px = scale_and_truncate(recipe.page_offset_x, scale);
  layout.offset_y_px = scale_and_truncate(recipe.page_offset_y, scale);

  const std::int32_t w = layout.canvas_width;
  const std::int32_t h = layout.canvas_height;
  const std::int32_t margin = layout.margin_px;
  const std::int32_t spacing = layout.spacing_px;

  // Tile rectangles and the quadrant regions used by special pages.
  if (slug == 2) {
    const std::int32_t tile_h = h - 2 * margin;
    const std::int32_t tile_w = (w - 2 * margin - spacing) / 2;
    layout.tiles = {
        PixelRect{margin, margin, tile_w, tile_h},
        PixelRect{corrected ? w - margin - tile_w : margin + tile_w + spacing, margin, tile_w, tile_h},
    };
  } else {
    const std::int32_t tile_w = (w - 2 * margin - spacing) / 2;
    const std::int32_t tile_h = (h - 2 * margin - spacing) / 2;
    const std::int32_t right = corrected ? w - margin - tile_w : margin + tile_w + spacing;
    const std::int32_t bottom = corrected ? h - margin - tile_h : margin + tile_h + spacing;
    layout.tiles = {
        PixelRect{margin, margin, tile_w, tile_h},
        PixelRect{right, margin, tile_w, tile_h},
        PixelRect{margin, bottom, tile_w, tile_h},
        PixelRect{right, bottom, tile_w, tile_h},
    };
  }
  for (const PixelRect& tile : layout.tiles) {
    if (tile.empty()) {
      return Error::make(ErrorCode::kInvalidArgument,
                         "边距或间距过大，图片区域没有剩余空间。",
                         "canvas=" + std::to_string(w) + "x" + std::to_string(h) +
                             "; margin=" + std::to_string(margin) +
                             "; spacing=" + std::to_string(spacing));
    }
  }

  // Look up each asset's source size once.
  auto find_size = [&](const std::string& asset_id) -> const AssetSize* {
    for (const AssetSize& size : asset_sizes) {
      if (size.asset_id == asset_id) {
        return &size;
      }
    }
    return nullptr;
  };

  layout.shows_page_numbers = recipe.show_page_num;

  for (std::int32_t logical_index = 0; logical_index < slug; ++logical_index) {
    const LogicalPage& page = entry.pages[static_cast<std::size_t>(logical_index)];
    const std::int32_t slot = visual_slot(logical_index, recipe.reading_mode);

    Placement placement;
    placement.logical_index = logical_index;
    placement.slot = slot;

    if (page.is_blank()) {
      // Blank: nothing is drawn, no page number.  Recorded so the renderer knows to
      // paint white and the UI can show the gap.
      placement.destination = layout.tiles[static_cast<std::size_t>(slot)];
      layout.placements.push_back(std::move(placement));
      continue;
    }

    const AssetSize* size = find_size(page.asset_id);
    if (size == nullptr) {
      return Error::make(ErrorCode::kAssetMissing, "缺少图片尺寸信息。",
                         "asset=" + page.asset_id);
    }
    if (size->width <= 0 || size->height <= 0) {
      return Error::make(ErrorCode::kUnsupportedFormat, "图片尺寸无效。",
                         "asset=" + page.asset_id + "; size=" + std::to_string(size->width) + "x" +
                             std::to_string(size->height));
    }

    placement.asset_id = page.asset_id;
    placement.special = !corrected && is_special_name(page.asset_id);
    placement.page_fit = placement.special ? PageFit::kGutter
                                           : page.options.fit.value_or(PageFit::kFill);

    if (placement.special) {
      // Special pages are fitted whole into a half-canvas or quadrant region and
      // aligned against the vertical centre axis, never cropped into the tile.
      const char* halign = "center";
      PixelRect region;
      if (slug == 2) {
        if (slot == 0) {
          // Left half: align to the centre axis on its right edge.
          region = PixelRect{0, 0, w / 2, h};
          halign = "right";
        } else {
          region = PixelRect{w / 2, 0, w - w / 2, h};
          halign = "left";
        }
      } else {
        const std::int32_t half_w = w / 2;
        const std::int32_t half_h = h / 2;
        switch (slot) {
          case 0:
            region = PixelRect{0, 0, half_w, half_h};
            halign = "right";
            break;
          case 1:
            region = PixelRect{half_w, 0, w - half_w, half_h};
            halign = "left";
            break;
          case 2:
            region = PixelRect{0, half_h, half_w, h - half_h};
            halign = "right";
            break;
          default:
            region = PixelRect{half_w, half_h, w - half_w, h - half_h};
            halign = "left";
            break;
        }
      }
      const auto fit = contain_fit(size->width, size->height, region, halign, "center");
      if (!fit.ok()) {
        return fit.error();
      }
      placement.fit_mode = FitMode::kContainFit;
      placement.used_free_region = true;
      placement.destination = PixelRect{fit->x, fit->y, fit->width, fit->height};
      placement.source_box =
          SourceBox{0.0, 0.0, static_cast<double>(size->width), static_cast<double>(size->height)};
      layout.placements.push_back(std::move(placement));
      // Special pages never carry a page number.
      continue;
    }

    const PixelRect& tile = layout.tiles[static_cast<std::size_t>(slot)];
    if (placement.page_fit == PageFit::kFill) {
      placement.fit_mode = FitMode::kCoverCrop;
      placement.destination = tile;
      const auto crop = cover_crop_box(size->width, size->height, tile.width, tile.height);
      if (!crop.ok()) {
        return crop.error();
      }
      placement.source_box = *crop;
    } else {
      placement.fit_mode = FitMode::kContainFit;
      const char* align = placement.page_fit == PageFit::kContain ? "center"
                                      : (slot % 2 == 0 ? "right" : "left");
      const auto fit = contain_fit(size->width, size->height, tile, align, "center");
      if (!fit.ok()) {
        return fit.error();
      }
      placement.destination = PixelRect{fit->x, fit->y, fit->width, fit->height};
      placement.source_box = SourceBox{0.0, 0.0, static_cast<double>(size->width),
                                       static_cast<double>(size->height)};
    }
    layout.placements.push_back(std::move(placement));

    if (!recipe.show_page_num || page.page_number <= 0) {
      continue;
    }

    // Page-number centre and offset, ported from generate_image.
    //   landscape: cx = tile_x + tile_w // 2, cy = h - margin // 2
    //              left slot x_off = -offset_x, right slot x_off = +offset_x
    //   portrait:  cx = tile_x + tile_w // 2, cy = tile_y + tile_h - margin // 2
    //              slots 0,2 use -offset_x, slots 1,3 use +offset_x
    TextCommand text;
    text.text = std::to_string(page.page_number);
    text.font_size_px = layout.font_size_px;
    text.slot_index = slot;
    const std::int32_t cx = tile.x + tile.width / 2;
    std::int32_t cy = 0;
    if (slug == 2) {
      cy = h - margin / 2;
    } else {
      cy = tile.y + tile.height - margin / 2;
    }
    const bool left_side = (slug == 2) ? (slot == 0) : (slot == 0 || slot == 2);
    const std::int32_t x_off = left_side ? -layout.offset_x_px : layout.offset_x_px;

    // The renderer measures the text with DirectWrite and re-centres on
    // (cx + x_off, cy + offset_y).  The plan records that centre as the box
    // origin so the renderer has one authoritative value to honour; any metric
    // difference is reported as a warning rather than silently changing geometry.
    text.x = cx + x_off;
    text.y = cy + layout.offset_y_px;
    layout.texts.push_back(std::move(text));
  }

  // Guide overlay.  Preview only: the export path never calls this, and the docs
  // forbid reference lines leaking into正式输出.
  if (recipe.show_guides) {
    auto add_vertical = [&](std::int32_t x) {
      GuideLine line;
      line.vertical = true;
      line.rect = PixelRect{x, 0, 0, h};
      layout.guides.push_back(line);
    };
    auto add_horizontal = [&](std::int32_t y) {
      GuideLine line;
      line.vertical = false;
      line.rect = PixelRect{0, y, w, 0};
      layout.guides.push_back(line);
    };
    auto add_rect = [&](const PixelRect& rect) {
      add_vertical(rect.x);
      add_vertical(rect.right());
      add_horizontal(rect.y);
      add_horizontal(rect.bottom());
    };

    add_vertical(w / 2);
    if (corrected) {
      if (slug == 4) {
        add_horizontal(h / 2);
      }
      for (const PixelRect& tile : layout.tiles) {
        add_rect(tile);
      }
    } else if (slug == 2) {
      add_rect(PixelRect{margin, margin, layout.tiles[0].width, h - 2 * margin});
      add_rect(PixelRect{margin + layout.tiles[0].width + spacing, margin,
                         layout.tiles[1].width, h - 2 * margin});
    } else {
      add_horizontal(h / 2);
      for (const PixelRect& tile : layout.tiles) {
        add_rect(tile);
      }
    }
  }

  return layout;
}

}  // namespace ccs::core

#include "ccs/app/cover_and_organize.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/file_output_service.h"
#include "ccs/core/asset_scan.h"
#include "ccs/core/layout.h"
#include "ccs/core/natural_sort.h"
#include "ccs/ports/image_encode.h"

namespace ccs::app {
namespace {

using adapters::win32::join_path;

core::Error cancelled_error() {
  return core::Error::make(core::ErrorCode::kCancelled, "任务已取消。");
}

// Composite one source image into a destination buffer at a fitted offset.
//
// Straight-alpha source over an opaque destination, matching the legacy
// `canvas.paste(image, pos, image)` which used the image's own alpha as the mask.
void blit(ports::RgbaImage& target, const ports::RgbaImage& source, std::int32_t dest_x,
          std::int32_t dest_y) {
  for (std::int32_t y = 0; y < source.height; ++y) {
    const std::int32_t ty = dest_y + y;
    if (ty < 0 || ty >= target.height) {
      continue;
    }
    for (std::int32_t x = 0; x < source.width; ++x) {
      const std::int32_t tx = dest_x + x;
      if (tx < 0 || tx >= target.width) {
        continue;
      }
      const std::size_t source_index =
          (static_cast<std::size_t>(y) * source.width + x) * 4;
      const std::size_t target_index =
          (static_cast<std::size_t>(ty) * target.width + tx) * 4;
      const int alpha = source.pixels[source_index + 3];
      if (alpha == 255) {
        std::memcpy(&target.pixels[target_index], &source.pixels[source_index], 4);
      } else if (alpha > 0) {
        for (int channel = 0; channel < 3; ++channel) {
          const int src = source.pixels[source_index + static_cast<std::size_t>(channel)];
          const int dst = target.pixels[target_index + static_cast<std::size_t>(channel)];
          target.pixels[target_index + static_cast<std::size_t>(channel)] =
              static_cast<std::uint8_t>((src * alpha + dst * (255 - alpha) + 127) / 255);
        }
        target.pixels[target_index + 3] = 255;
      }
    }
  }
}

// Fill a rectangle with a solid colour.
void fill_rect(ports::RgbaImage& target, const core::PixelRect& rect, std::uint8_t r,
               std::uint8_t g, std::uint8_t b) {
  for (std::int32_t y = rect.y; y < rect.bottom(); ++y) {
    if (y < 0 || y >= target.height) {
      continue;
    }
    for (std::int32_t x = rect.x; x < rect.right(); ++x) {
      if (x < 0 || x >= target.width) {
        continue;
      }
      const std::size_t index = (static_cast<std::size_t>(y) * target.width + x) * 4;
      target.pixels[index + 0] = r;
      target.pixels[index + 1] = g;
      target.pixels[index + 2] = b;
      target.pixels[index + 3] = 255;
    }
  }
}

// Scale a source image to the fitted size (nearest neighbour: the cover path only needs the
// geometry to be right, and the renderer-quality question belongs to the collage path which
// is already measured).
ports::RgbaImage scale_to(const ports::RgbaImage& source, std::int32_t width,
                          std::int32_t height) {
  ports::RgbaImage result;
  result.width = std::max<std::int32_t>(1, width);
  result.height = std::max<std::int32_t>(1, height);
  result.has_alpha = source.has_alpha;
  result.pixels.resize(result.byte_size());
  for (std::int32_t y = 0; y < result.height; ++y) {
    const std::int32_t sy =
        std::min(source.height - 1, static_cast<std::int32_t>(
                                        (static_cast<std::int64_t>(y) * source.height) /
                                        result.height));
    for (std::int32_t x = 0; x < result.width; ++x) {
      const std::int32_t sx =
          std::min(source.width - 1, static_cast<std::int32_t>(
                                         (static_cast<std::int64_t>(x) * source.width) /
                                         result.width));
      const std::size_t source_index =
          (static_cast<std::size_t>(sy) * source.width + sx) * 4;
      const std::size_t target_index = (static_cast<std::size_t>(y) * result.width + x) * 4;
      std::memcpy(&result.pixels[target_index], &source.pixels[source_index], 4);
    }
  }
  return result;
}

// Draw one dashed crop-mark line into an image.
//
// Crop marks ARE part of the canvas output (the docs require them in the exported canvas,
// unlike the preview-only guides), so this writes real black pixels into the buffer.
void draw_dashed_line(ports::RgbaImage& target, const core::CropMarkLine& line) {
  constexpr std::int32_t kDash = 10;
  constexpr std::int32_t kGap = 7;
  auto put = [&](std::int32_t x, std::int32_t y) {
    if (x < 0 || y < 0 || x >= target.width || y >= target.height) {
      return;
    }
    const std::size_t index = (static_cast<std::size_t>(y) * target.width + x) * 4;
    target.pixels[index + 0] = 0;
    target.pixels[index + 1] = 0;
    target.pixels[index + 2] = 0;
    target.pixels[index + 3] = 255;
  };
  if (line.x1 == line.x2) {
    const std::int32_t from = std::min(line.y1, line.y2);
    const std::int32_t to = std::max(line.y1, line.y2);
    for (std::int32_t y = from; y < to; y += kDash + kGap) {
      for (std::int32_t step = 0; step < kDash && y + step < to; ++step) {
        put(line.x1, y + step);
      }
    }
  } else if (line.y1 == line.y2) {
    const std::int32_t from = std::min(line.x1, line.x2);
    const std::int32_t to = std::max(line.x1, line.x2);
    for (std::int32_t x = from; x < to; x += kDash + kGap) {
      for (std::int32_t step = 0; step < kDash && x + step < to; ++step) {
        put(x + step, line.y1);
      }
    }
  }
}

}  // namespace

core::Result<CoverExportSummary> export_cover(const CoverExportRequest& request,
                                              ProgressSink progress,
                                              const CancelToken& cancel) {
  // Build the image-size table the planner needs, and load the pixels once.
  std::vector<core::CoverImageSize> sizes;
  std::vector<std::pair<core::CoverRegion, ports::RgbaImage>> loaded;

  adapters::WicImageDecoder decoder;
  std::int64_t step = 0;
  const auto total = static_cast<std::int64_t>(request.images.size()) + 1;
  for (const CoverInputImage& input : request.images) {
    if (cancel.is_cancelled()) {
      return cancelled_error();
    }
    core::CoverImageSize size;
    size.region = input.region;
    size.present = false;
    if (!input.utf8_path.empty() && adapters::win32::is_file(input.utf8_path)) {
      ports::DecodeOptions options;
      options.apply_exif = true;
      const auto image = decoder.decode(input.utf8_path, options);
      if (!image.ok()) {
        return image.error();
      }
      size.present = true;
      size.width = image->width;
      size.height = image->height;
      loaded.emplace_back(input.region, *image);
    }
    sizes.push_back(size);
    ++step;
    if (progress) {
      progress("loading", step, total);
    }
  }

  const auto plan = core::plan_cover(request.settings, sizes);
  if (!plan.ok()) {
    return plan.error();
  }

  CoverExportSummary summary;
  summary.sizes_text = core::cover_sizes_text(plan->pixels);
  summary.page_count = static_cast<std::int32_t>(plan->pages.size());

  FileOutputService output;
  // The three cover artefacts (canvas, unfold, size report) are complementary and the user
  // is expected to produce them into one folder. Merging keeps the earlier files instead of
  // moving them to a backup, so all three survive; a name clash is refused rather than
  // overwritten (see ExistingTargetPolicy).
  const auto begun = output.begin(request.utf8_output_dir, "exportCover",
                                  ports::ExistingTargetPolicy::kMergeIntoTarget);
  if (!begun.ok()) {
    return begun.error();
  }

  const std::string extension = request.jpeg ? ".jpg" : ".png";
  ports::EncodeOptions encode;
  encode.format = request.jpeg ? ports::ImageFormat::kJpeg : ports::ImageFormat::kPng;
  encode.dpi = request.settings.dpi;
  encode.flatten_white = request.jpeg;

  // The size report is a text artefact for the "导出区域尺寸信息" action.
  if (request.output == CoverOutput::kSizes) {
    const std::string name = request.base_name + ".txt";
    const std::vector<std::uint8_t> bytes(summary.sizes_text.begin(), summary.sizes_text.end());
    const auto written =
        adapters::win32::write_file_atomic(join_path(output.staging_path(), name), bytes);
    if (!written.ok()) {
      output.rollback();
      return written.error();
    }
    const auto noted = output.note_written(name);
    if (!noted.ok()) {
      output.rollback();
      return noted.error();
    }
    summary.summary.produced_names.push_back(name);
    if (!output.verify().ok()) {
      output.rollback();
      return core::Error::make(core::ErrorCode::kInternalError, "尺寸信息写入校验失败。");
    }
    const auto committed = output.commit();
    if (!committed.ok()) {
      output.rollback();
      return committed.error();
    }
    return summary;
  }

  // Build each composite once: either the full unfold (normal mode) or the two puzzle
  // combinations.
  //
  // Guard the allocation BEFORE reserving pixels.  A geometry that slips through validation
  // with an absurd size would otherwise ask for an allocation that can never succeed: on
  // Windows the resize either throws or the machine starts thrashing, and the user sees a
  // hang rather than an error. Refusing with a clear code is the only acceptable outcome.
  constexpr std::uint64_t kMaxCompositePixels = 400'000'000ULL;  // ~400 MP, far above A0@600
  for (const core::CoverComposite& composite : plan->composites) {
    if (composite.width <= 0 || composite.height <= 0) {
      output.rollback();
      return core::Error::make(core::ErrorCode::kInvalidArgument, "封面尺寸无效。",
                               "w=" + std::to_string(composite.width) +
                                   " h=" + std::to_string(composite.height));
    }
    const std::uint64_t pixels =
        static_cast<std::uint64_t>(composite.width) * static_cast<std::uint64_t>(composite.height);
    // The multiplication itself can overflow, so verify by division.
    if (pixels / static_cast<std::uint64_t>(composite.width) !=
            static_cast<std::uint64_t>(composite.height) ||
        pixels > kMaxCompositePixels) {
      output.rollback();
      return core::Error::make(
          core::ErrorCode::kMemoryLimit, "封面像素尺寸超出可处理范围。",
          std::to_string(composite.width) + "x" + std::to_string(composite.height));
    }
  }

  std::vector<ports::RgbaImage> composites;
  composites.reserve(plan->composites.size());
  for (const core::CoverComposite& composite : plan->composites) {
    if (cancel.is_cancelled()) {
      output.rollback();
      return cancelled_error();
    }
    ports::RgbaImage canvas;
    canvas.width = composite.width;
    canvas.height = composite.height;
    canvas.has_alpha = true;
    canvas.pixels.assign(canvas.byte_size(), 0);

    for (const core::CoverPlacement& placement : composite.placements) {
      // A region with no image gets its background: white for covers and flaps, the spine
      // colour for the spine.
      const bool is_spine = placement.slot == core::CoverRegion::kSpine;
      if (placement.background_only) {
        if (is_spine && composite.draws_spine_color) {
          const std::uint32_t rgb = composite.spine_color_rgb;
          fill_rect(canvas, placement.target,
                    static_cast<std::uint8_t>((rgb >> 16) & 0xFF),
                    static_cast<std::uint8_t>((rgb >> 8) & 0xFF),
                    static_cast<std::uint8_t>(rgb & 0xFF));
        } else {
          fill_rect(canvas, placement.target, 255, 255, 255);
        }
        continue;
      }

      const auto found = std::find_if(
          loaded.begin(), loaded.end(),
          [&](const std::pair<core::CoverRegion, ports::RgbaImage>& entry) {
            return entry.first == placement.slot;
          });
      if (found == loaded.end()) {
        continue;
      }
      // Contain-fit: the whole image, scaled, centred in the region, never cropped.
      const ports::RgbaImage scaled =
          scale_to(found->second, placement.fitted.width, placement.fitted.height);
      blit(canvas, scaled, placement.fitted.x, placement.fitted.y);
    }
    composites.push_back(std::move(canvas));
  }

  if (request.output == CoverOutput::kUnfold) {
    // The unfold is written at its own size, never scaled to the canvas.  In puzzle mode the
    // two combinations are stacked vertically, matching the legacy composite.
    std::int32_t total_width = 0;
    std::int32_t total_height = 0;
    if (composites.size() == 1) {
      total_width = composites[0].width;
      total_height = composites[0].height;
    } else {
      for (const ports::RgbaImage& composite : composites) {
        total_width = std::max(total_width, composite.width);
        total_height += composite.height;
      }
    }
    ports::RgbaImage unfold;
    unfold.width = total_width;
    unfold.height = total_height;
    unfold.has_alpha = true;
    unfold.pixels.assign(unfold.byte_size(), 0);
    std::int32_t offset_y = 0;
    for (const ports::RgbaImage& composite : composites) {
      const std::int32_t offset_x = (total_width - composite.width) / 2;
      blit(unfold, composite, offset_x, offset_y);
      offset_y += composite.height;
    }

    const std::string name = request.base_name + "_展开图" + extension;
    const auto written = ports::write_image_file(join_path(output.staging_path(), name), unfold,
                                                encode);
    if (!written.ok()) {
      output.rollback();
      return written.error();
    }
    const auto noted = output.note_written(name);
    if (!noted.ok()) {
      output.rollback();
      return noted.error();
    }
    summary.summary.produced_names.push_back(name);
    ++summary.summary.pages_written;
  } else {
    // Canvas mode: paste each composite through its window.  The composite is NOT scaled;
    // only the intersecting part lands on the canvas, which is the rule the docs stress.
    for (std::size_t i = 0; i < plan->pages.size(); ++i) {
      if (cancel.is_cancelled()) {
        output.rollback();
        return cancelled_error();
      }
      const core::CoverPage& page = plan->pages[i];
      ports::RgbaImage canvas;
      canvas.width = page.canvas_width;
      canvas.height = page.canvas_height;
      canvas.has_alpha = false;
      canvas.pixels.assign(canvas.byte_size(), 255);

      for (const core::PasteWindow& window : page.windows) {
        if (window.composite_index >= composites.size()) {
          continue;
        }
        const ports::RgbaImage& composite = composites[window.composite_index];
        // Copy only the intersection: source rect into canvas rect.
        for (std::int32_t y = 0; y < window.visible.height; ++y) {
          for (std::int32_t x = 0; x < window.visible.width; ++x) {
            const std::int32_t sx = window.source.x + x;
            const std::int32_t sy = window.source.y + y;
            if (sx < 0 || sy < 0 || sx >= composite.width || sy >= composite.height) {
              continue;
            }
            const std::int32_t tx = window.visible.x + x;
            const std::int32_t ty = window.visible.y + y;
            if (tx < 0 || ty < 0 || tx >= canvas.width || ty >= canvas.height) {
              continue;
            }
            const std::size_t source_index =
                (static_cast<std::size_t>(sy) * composite.width + sx) * 4;
            const std::size_t target_index =
                (static_cast<std::size_t>(ty) * canvas.width + tx) * 4;
            std::memcpy(&canvas.pixels[target_index], &composite.pixels[source_index], 4);
          }
        }
      }

      // Crop marks are painted INTO the canvas (unlike guides).
      if (i < plan->page_crop_marks.size()) {
        for (const core::CropMarkLine& line : plan->page_crop_marks[i]) {
          draw_dashed_line(canvas, line);
        }
      }

      std::string name = request.base_name;
      if (plan->pages.size() > 1) {
        name += "_" + std::string(i + 1 < 10 ? "0" : "") + std::to_string(i + 1);
      }
      name += extension;
      const auto written =
          ports::write_image_file(join_path(output.staging_path(), name), canvas, encode);
      if (!written.ok()) {
        output.rollback();
        return written.error();
      }
      const auto noted = output.note_written(name);
      if (!noted.ok()) {
        output.rollback();
        return noted.error();
      }
      summary.summary.produced_names.push_back(name);
      ++summary.summary.pages_written;
    }
  }

  if (progress) {
    progress("writing", total, total);
  }

  const auto verified = output.verify();
  if (!verified.ok()) {
    output.rollback();
    return verified.error();
  }
  const auto committed = output.commit();
  if (!committed.ok()) {
    output.rollback();
    return committed.error();
  }
  return summary;
}

core::Result<CoverPreview> render_cover_preview(const core::CoverSettings& settings,
                                                 const std::vector<CoverInputImage>& images,
                                                 CoverOutput which,
                                                 std::int32_t max_long_edge,
                                                 std::int32_t page_index) {
  // Build the plan exactly as the export does: same sizes, same geometry, same composites.
  std::vector<core::CoverImageSize> sizes;
  std::vector<std::pair<core::CoverRegion, ports::RgbaImage>> loaded;
  adapters::WicImageDecoder decoder;
  const auto limit = max_long_edge > 0 ? std::min(max_long_edge, 2048) : 1400;
  for (const CoverInputImage& input : images) {
    core::CoverImageSize size;
    size.region = input.region;
    size.present = false;
    if (!input.utf8_path.empty() && adapters::win32::is_file(input.utf8_path)) {
      const auto full_size = decoder.probe(input.utf8_path);
      if (!full_size.ok()) return full_size.error();
      ports::DecodeOptions options;
      options.apply_exif = true;
      options.max_dimension = limit;
      const auto image = decoder.decode(input.utf8_path, options);
      if (!image.ok()) {
        return image.error();
      }
      size.present = true;
      size.width = full_size->width;
      size.height = full_size->height;
      loaded.emplace_back(input.region, *image);
    }
    sizes.push_back(size);
  }

  const auto plan = core::plan_cover(settings, sizes);
  if (!plan.ok()) {
    return plan.error();
  }

  CoverPreview preview;
  preview.geometry = plan->pixels;
  preview.page_count = static_cast<std::int32_t>(plan->pages.size());
  for (const core::CoverComposite& composite : plan->composites) {
    preview.unfold_width = std::max(preview.unfold_width, composite.width);
    preview.unfold_height += composite.height;
  }

  std::vector<std::pair<std::int32_t, std::int32_t>> unfold_origins;
  std::int32_t unfold_y = 0;
  for (const core::CoverComposite& composite : plan->composites) {
    const std::int32_t x = (preview.unfold_width - composite.width) / 2;
    unfold_origins.emplace_back(x, unfold_y);
    for (const core::CoverPlacement& placement : composite.placements) {
      auto target = placement.target;
      target.x += x;
      target.y += unfold_y;
      if (target.width > 0 && target.height > 0) {
        preview.unfold_regions.emplace_back(placement.slot, target);
      }
    }
    unfold_y += composite.height;
  }
  for (const core::CoverPage& page : plan->pages) {
    auto& windows = preview.unfold_windows.emplace_back();
    for (const core::PasteWindow& window : page.windows) {
      const auto& composite = plan->composites[window.composite_index];
      auto source = window.source;
      preview.unfold_exceeds_canvas |= source.width < composite.width || source.height < composite.height;
      source.x += unfold_origins[window.composite_index].first;
      source.y += unfold_origins[window.composite_index].second;
      if (source.width > 0 && source.height > 0) windows.push_back(source);
    }
  }

  const bool unfold = which == CoverOutput::kUnfold;
  if (!unfold && (page_index < 0 || page_index >= preview.page_count)) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "封面画布页码超出范围。");
  }
  const auto width = unfold ? preview.unfold_width : plan->pages[page_index].canvas_width;
  const auto height = unfold ? preview.unfold_height : plan->pages[page_index].canvas_height;
  if (width <= 0 || height <= 0) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "封面尺寸无效。");
  }
  preview.scale = std::min(1.0, static_cast<double>(limit) / std::max(width, height));
  const auto scale = [factor = preview.scale](std::int32_t value) {
    return static_cast<std::int32_t>(value * factor + 0.5);
  };
  const auto scale_rect = [&](const core::PixelRect& rect) -> core::PixelRect {
    const auto x = scale(rect.x);
    const auto y = scale(rect.y);
    return {x, y, scale(rect.right()) - x, scale(rect.bottom()) - y};
  };

  // Compose in display pixels. All rectangles returned to the caller remain in full
  // resolution so the guide overlays follow the same plan as the exported image.
  std::vector<ports::RgbaImage> composites;
  for (const core::CoverComposite& composite : plan->composites) {
    ports::RgbaImage canvas;
    canvas.width = std::max(1, scale(composite.width));
    canvas.height = std::max(1, scale(composite.height));
    canvas.has_alpha = true;
    canvas.pixels.assign(canvas.byte_size(), 0);
    for (const core::CoverPlacement& placement : composite.placements) {
      const bool is_spine = placement.slot == core::CoverRegion::kSpine;
      const auto target = scale_rect(placement.target);
      if (placement.background_only) {
        if (is_spine && composite.draws_spine_color) {
          const std::uint32_t rgb = composite.spine_color_rgb;
          fill_rect(canvas, target,
                    static_cast<std::uint8_t>((rgb >> 16) & 0xFF),
                    static_cast<std::uint8_t>((rgb >> 8) & 0xFF),
                    static_cast<std::uint8_t>(rgb & 0xFF));
        } else {
          fill_rect(canvas, target, 255, 255, 255);
        }
        continue;
      }
      const auto found = std::find_if(
          loaded.begin(), loaded.end(),
          [&](const std::pair<core::CoverRegion, ports::RgbaImage>& entry) {
            return entry.first == placement.slot;
          });
      if (found == loaded.end()) {
        continue;
      }
      const auto fitted = scale_rect(placement.fitted);
      if (fitted.width <= 0 || fitted.height <= 0) continue;
      const ports::RgbaImage scaled = scale_to(found->second, fitted.width, fitted.height);
      blit(canvas, scaled, fitted.x, fitted.y);
    }
    composites.push_back(std::move(canvas));
  }

  ports::RgbaImage image;
  image.width = std::max(1, scale(width));
  image.height = std::max(1, scale(height));
  image.has_alpha = unfold;
  image.pixels.assign(image.byte_size(), unfold ? 0 : 255);
  if (unfold) {
    for (std::size_t i = 0; i < composites.size(); ++i) {
      const auto& [x, y] = unfold_origins[i];
      blit(image, composites[i], scale(x), scale(y));
    }
  } else {
    const core::CoverPage& page = plan->pages[page_index];
    for (const core::PasteWindow& window : page.windows) {
      if (window.composite_index >= composites.size()) {
        continue;
      }
      const ports::RgbaImage& composite = composites[window.composite_index];
      const auto source = scale_rect(window.source);
      const auto visible = scale_rect(window.visible);
      for (std::int32_t y = 0; y < std::min(visible.height, source.height); ++y) {
        for (std::int32_t x = 0; x < std::min(visible.width, source.width); ++x) {
          const std::int32_t sx = source.x + x;
          const std::int32_t sy = source.y + y;
          if (sx < 0 || sy < 0 || sx >= composite.width || sy >= composite.height) {
            continue;
          }
          const std::int32_t tx = visible.x + x;
          const std::int32_t ty = visible.y + y;
          if (tx < 0 || ty < 0 || tx >= image.width || ty >= image.height) {
            continue;
          }
          const std::size_t source_index =
              (static_cast<std::size_t>(sy) * composite.width + sx) * 4;
          const std::size_t target_index = (static_cast<std::size_t>(ty) * image.width + tx) * 4;
          std::memcpy(&image.pixels[target_index], &composite.pixels[source_index], 4);
        }
      }
    }
  }

  preview.width = image.width;
  preview.height = image.height;

  ports::EncodeOptions encode;
  encode.format = ports::ImageFormat::kPng;
  encode.dpi = settings.dpi;
  const auto png = ports::encode_image(image, encode);
  if (!png.ok()) {
    return png.error();
  }
  preview.png = *png;
  return preview;
}

const char* organize_state_name(OrganizeState state) noexcept {
  switch (state) {
    case OrganizeState::kDone: return "done";
    case OrganizeState::kSkipped: return "skipped";
    case OrganizeState::kFailed: return "failed";
    case OrganizeState::kNotAttempted: return "notAttempted";
  }
  return "notAttempted";
}

core::Result<std::vector<OrganizeCandidate>> scan_organize_candidates(
    const std::string& utf8_root) {
  if (!adapters::win32::is_directory(utf8_root)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "所选根目录不存在。", utf8_root);
  }
  const auto entries = adapters::win32::list_directory_entries(utf8_root);
  if (!entries.ok()) {
    return entries.error();
  }

  // Only first-level directories whose name contains "temp", case-insensitively -- the
  // legacy FinalPage.scan rule. Natural order is applied afterwards so the list matches what
  // the old program showed rather than the filesystem's arbitrary enumeration order.
  std::vector<std::string> names;
  for (const std::string& name : *entries) {
    if (!adapters::win32::is_directory(join_path(utf8_root, name))) {
      continue;
    }
    if (!core::is_temp_candidate(name)) {
      continue;
    }
    names.push_back(name);
  }
  std::sort(names.begin(), names.end(), [](const std::string& lhs, const std::string& rhs) {
    return core::compare_natural(lhs, rhs) < 0;
  });

  std::vector<OrganizeCandidate> candidates;
  candidates.reserve(names.size());
  std::uint64_t index = 0;
  for (const std::string& name : names) {
    OrganizeCandidate candidate;
    candidate.candidate_id = "cand-" + std::to_string(++index);
    candidate.display_name = name;
    candidate.utf8_path = join_path(utf8_root, name);
    // A measurement failure must not hide the candidate: it is still something the user may
    // want to keep. The counts simply stay zero.
    const auto measured = adapters::win32::measure_tree(candidate.utf8_path);
    if (measured.ok()) {
      candidate.file_count = measured->file_count;
      candidate.directory_count = measured->directory_count;
      candidate.total_bytes = measured->total_bytes;
    }
    candidates.push_back(std::move(candidate));
  }
  return candidates;
}

namespace {

// A destination that is already occupied must never be overwritten silently. Returns the
// unique backup path to use, or empty when backup is disabled.
std::string unique_backup_path(const std::string& destination) {
  for (int attempt = 1; attempt <= 999; ++attempt) {
    const std::string candidate =
        destination + ".bak-" + std::to_string(attempt);
    if (!adapters::win32::exists(candidate)) {
      return candidate;
    }
  }
  return {};
}

// Move one directory, verifying a cross-volume copy before removing the source.
core::Result<std::string> move_directory_verified(const std::string& source,
                                                  const std::string& destination) {
  const auto renamed = adapters::win32::rename_path(source, destination);
  if (renamed.ok()) {
    return std::string("rename");
  }
  // Different volume (or a locked parent): copy the whole tree, verify each file, and only
  // then remove the source. The old code called copy_file_verified on the DIRECTORY, which
  // is CopyFileExW and cannot copy a directory at all, so every cross-volume move failed.
  const auto copied = adapters::win32::copy_directory_verified(source, destination);
  if (!copied.ok()) {
    return copied.error();
  }
  const auto removed = adapters::win32::remove_directory_tree(source);
  if (!removed.ok()) {
    return core::Error::make(core::ErrorCode::kPermissionDenied,
                             "已复制并校验目标目录，但无法移除源目录；源数据仍然完整。",
                             "source=" + source + "; detail=" + removed.error().message);
  }
  return std::string("copy+verify");
}

// Fold one line of the tree listing into the running hash.
void hash_line(std::uint64_t& hash, const std::string& line) {
  for (char c : line) {
    hash ^= static_cast<std::uint8_t>(c);
    hash *= 1099511628211ull;
  }
  // A separator between fields, so "ab|c" and "a|bc" cannot collide.
  hash ^= 0xFFu;
  hash *= 1099511628211ull;
}

void hash_tree(std::uint64_t& hash, const std::string& directory,
               const std::string& relative_prefix, int depth) {
  // Depth guard: a self-referential tree would otherwise recurse without end. Reparse
  // points are skipped below, so this is defence in depth rather than the main protection.
  if (depth > 64) {
    hash_line(hash, "depth-limit");
    return;
  }
  const auto entries = adapters::win32::list_directory_entries(directory);
  if (!entries.ok()) {
    hash_line(hash, "unreadable:" + directory);
    return;
  }
  std::vector<std::string> names = *entries;
  std::sort(names.begin(), names.end(),
            [](const std::string& a, const std::string& b) { return a < b; });
  for (const std::string& name : names) {
    const std::string full = join_path(directory, name);
    const std::string relative =
        relative_prefix.empty() ? name : relative_prefix + "/" + name;
    // A reparse point is recorded by name only: following it would let a link make two
    // different directories look identical.
    const auto reparse = adapters::win32::is_reparse_point(full);
    if (reparse.ok() && *reparse) {
      hash_line(hash, relative + "|link");
      continue;
    }
    const auto stat = adapters::win32::stat_path(full);
    if (!stat.ok()) {
      hash_line(hash, relative + "|stat-failed");
      continue;
    }
    if (stat->is_directory) {
      hash_line(hash, relative + "|dir");
      hash_tree(hash, full, relative, depth + 1);
    } else {
      hash_line(hash, relative + "|file|" + std::to_string(stat->size_bytes) + "|" +
                           std::to_string(stat->modified_ticks));
    }
  }
}

}  // namespace

core::Result<std::string> directory_fingerprint(const std::string& utf8_path) {
  if (!adapters::win32::is_directory(utf8_path)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "目录不存在。", utf8_path);
  }
  std::uint64_t hash = 1469598103934665603ull;  // FNV-1a offset basis
  hash_tree(hash, utf8_path, std::string(), 0);
  char buffer[20];
  std::snprintf(buffer, sizeof(buffer), "%016llx",
                static_cast<unsigned long long>(hash));
  return std::string(buffer);
}

core::Result<OrganizeSummary> plan_organize(const OrganizeRequest& request,
                                            bool include_all_skipped) {
  if (request.utf8_target_dir.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "未选择目标目录。");
  }
  if (request.items.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可整理的目录。");
  }
  // Refuse up front when something must be isolated but there is nowhere to isolate it to.
  // The alternative -- silently "keeping" it, or worse deleting it -- is exactly what the
  // docs forbid, so this is a hard error rather than a per-item skip.
  if (request.utf8_quarantine_dir.empty()) {
    for (const OrganizeItem& item : request.items) {
      if (item.action != OrganizeAction::kKeep) {
        return core::Error::make(core::ErrorCode::kInvalidArgument,
                                 "未选择隔离目录；未保留的项目不会被永久删除。");
      }
    }
  }

  OrganizeSummary summary;
  for (const OrganizeItem& item : request.items) {
    OrganizeOperation operation;
    operation.source = item.utf8_path;
    operation.action = item.action == OrganizeAction::kKeep ? "keep" : "isolate";
    const std::string name = adapters::win32::file_name(item.utf8_path);

    if (!adapters::win32::is_directory(item.utf8_path)) {
      operation.state = OrganizeState::kSkipped;
      operation.error = "目录不存在";
      summary.warnings.push_back("目录不存在，已跳过：" + item.utf8_path);
      ++summary.skipped;
      summary.operations.push_back(std::move(operation));
      continue;
    }
    // A reparse-point source is refused, not followed: removing the "source" of a junction
    // after copying would leave the real data elsewhere and confuse the result.
    const auto reparse = adapters::win32::is_reparse_point(item.utf8_path);
    if (reparse.ok() && *reparse) {
      operation.state = OrganizeState::kSkipped;
      operation.error = "源路径是重解析点";
      summary.warnings.push_back("源路径是重解析点，已跳过：" + name);
      ++summary.skipped;
      summary.operations.push_back(std::move(operation));
      continue;
    }

    const std::string& base =
        item.action == OrganizeAction::kKeep ? request.utf8_target_dir
                                            : request.utf8_quarantine_dir;
    if (base.empty()) {
      operation.state = OrganizeState::kSkipped;
      operation.error = "未选择隔离目录";
      ++summary.skipped;
      summary.warnings.push_back("存在未保留项目但没有隔离目录，已跳过：" + name);
      summary.operations.push_back(std::move(operation));
      continue;
    }

    // Nesting checks in both directions: moving a directory into itself, or into something
    // it contains, would either fail halfway or recurse forever.
    const auto target_inside = adapters::win32::is_same_or_under(base, item.utf8_path);
    if (target_inside.ok() && *target_inside) {
      operation.state = OrganizeState::kSkipped;
      operation.error = "目标目录位于待整理目录内部";
      summary.warnings.push_back("目标目录位于待整理目录内部，已跳过：" + name);
      ++summary.skipped;
      summary.operations.push_back(std::move(operation));
      continue;
    }
    const auto source_inside = adapters::win32::is_same_or_under(item.utf8_path, base);
    if (source_inside.ok() && *source_inside) {
      operation.state = OrganizeState::kSkipped;
      operation.error = "待整理目录位于目标目录内部";
      summary.warnings.push_back("待整理目录已在目标目录内，已跳过：" + name);
      ++summary.skipped;
      summary.operations.push_back(std::move(operation));
      continue;
    }

    operation.destination = join_path(base, name);
    if (adapters::win32::exists(operation.destination)) {
      // Occupied. Either we back up the existing entry, or we report a conflict and skip.
      if (!request.backup_existing) {
        operation.state = OrganizeState::kSkipped;
        operation.error = "目标位置已存在同名项目";
        summary.warnings.push_back("目标位置已存在同名项目，已跳过：" + operation.destination);
        ++summary.skipped;
        summary.operations.push_back(std::move(operation));
        continue;
      }
      operation.backup_path = unique_backup_path(operation.destination);
      if (operation.backup_path.empty()) {
        operation.state = OrganizeState::kSkipped;
        operation.error = "无法生成备份路径";
        ++summary.skipped;
        summary.operations.push_back(std::move(operation));
        continue;
      }
    }

    if (item.action == OrganizeAction::kKeep) {
      ++summary.kept;
    } else {
      ++summary.isolated;
    }
    // Record what the source looked like at plan time. Execution re-plans and compares, so
    // a directory swapped between preview and confirm is detected rather than moved.
    const auto fingerprint = directory_fingerprint(item.utf8_path);
    if (!fingerprint.ok()) {
      operation.state = OrganizeState::kSkipped;
      operation.error = "无法读取待整理目录的内容";
      summary.warnings.push_back("无法读取待整理目录，已跳过：" + name);
      ++summary.skipped;
      // Undo the counted intent so the totals describe what can actually run.
      if (item.action == OrganizeAction::kKeep) {
        --summary.kept;
      } else {
        --summary.isolated;
      }
      summary.operations.push_back(std::move(operation));
      continue;
    }
    operation.source_fingerprint = *fingerprint;
    operation.state = OrganizeState::kNotAttempted;
    summary.operations.push_back(std::move(operation));
  }

  if (summary.kept + summary.isolated == 0 && !include_all_skipped) {
    return core::Error::make(core::ErrorCode::kOutputConflict,
                             "没有可以执行的操作：所有候选目录都被跳过。",
                             "skipped=" + std::to_string(summary.skipped));
  }
  return summary;
}

OrganizePlanDrift verify_organize_plan(const OrganizeRequest& request,
                                       const OrganizeSummary& confirmed) {
  OrganizePlanDrift drift;
  const auto now = plan_organize(request);
  if (!now.ok()) {
    drift.ok = false;
    drift.changes.push_back("无法重新生成整理计划：" + now.error().message);
    return drift;
  }

  // Compare per source directory rather than per position: the page may reorder nothing,
  // but a directory that vanished makes the lists different lengths, and positional
  // comparison would then blame the wrong item.
  auto find_operation = [](const OrganizeSummary& summary,
                           const std::string& source) -> const OrganizeOperation* {
    for (const OrganizeOperation& operation : summary.operations) {
      if (operation.source == source) {
        return &operation;
      }
    }
    return nullptr;
  };

  for (const OrganizeOperation& before : confirmed.operations) {
    const OrganizeOperation* after = find_operation(*now, before.source);
    const std::string name = adapters::win32::file_name(before.source);
    if (after == nullptr) {
      drift.ok = false;
      drift.changes.push_back("「" + name + "」不再出现在本次扫描中。");
      continue;
    }
    if (!before.source_fingerprint.empty() && after->source_fingerprint != before.source_fingerprint) {
      drift.ok = false;
      drift.changes.push_back("「" + name + "」的内容在预览之后发生了变化。");
    }
    if (after->destination != before.destination) {
      drift.ok = false;
      drift.changes.push_back("「" + name + "」的目标位置已改变：" + before.destination +
                              " → " + after->destination);
    }
    if (after->backup_path != before.backup_path) {
      drift.ok = false;
      drift.changes.push_back("「" + name + "」的备份位置已改变：" +
                              (before.backup_path.empty() ? std::string("（无）")
                                                          : before.backup_path) +
                              " → " +
                              (after->backup_path.empty() ? std::string("（无）")
                                                          : after->backup_path));
    }
    const bool before_planned = before.state == OrganizeState::kNotAttempted;
    const bool after_planned = after->state == OrganizeState::kNotAttempted;
    if (before_planned && !after_planned) {
      // The most common real case: the target entry was created after the preview, so the
      // confirmed "will move" became a "would skip".
      drift.ok = false;
      drift.changes.push_back("「" + name + "」现在无法执行：" + after->error);
    }
  }
  return drift;
}

core::Result<OrganizeSummary> execute_organize(const OrganizeRequest& request,
                                               ProgressSink progress,
                                               const CancelToken& cancel) {
  const auto planned = plan_organize(request);
  if (!planned.ok()) {
    return planned.error();
  }
  OrganizeSummary summary = *planned;

  // Ensure both destinations exist before moving anything.
  for (const std::string& directory : {request.utf8_target_dir, request.utf8_quarantine_dir}) {
    if (directory.empty()) {
      continue;
    }
    const auto created = adapters::win32::create_directories(directory);
    if (!created.ok()) {
      return created.error();
    }
  }

  const auto total = static_cast<std::int64_t>(summary.operations.size());
  std::int64_t done = 0;
  for (OrganizeOperation& operation : summary.operations) {
    if (cancel.is_cancelled()) {
      // Everything not yet attempted stays kNotAttempted so the UI can say "not started"
      // rather than implying it failed. Already-completed moves are NOT rolled back: the
      // summary reports exactly what happened. See the header of 01 §8.
      summary.cancelled = true;
      summary.warnings.push_back("整理已取消；已完成的移动不会被回滚。");
      break;
    }

    // Preserve a pre-existing destination before the move, when the user allowed it.
    if (!operation.backup_path.empty()) {
      const auto backed_up =
          adapters::win32::rename_path(operation.destination, operation.backup_path);
      if (!backed_up.ok()) {
        operation.state = OrganizeState::kFailed;
        operation.error = "无法备份已存在的目标：" + backed_up.error().message;
        ++summary.failed;
        summary.warnings.push_back("无法备份已存在的目标，已跳过：" + operation.destination);
        ++done;
        if (progress) {
          progress("organizing", done, total);
        }
        continue;
      }
    }

    const auto moved = move_directory_verified(operation.source, operation.destination);
    if (moved.ok()) {
      operation.performed = true;
      operation.state = OrganizeState::kDone;
      operation.method = *moved;
      ++summary.done;
    } else {
      operation.state = OrganizeState::kFailed;
      operation.error = moved.error().message;
      ++summary.failed;
      summary.warnings.push_back("无法移动：" + operation.source + "（" +
                                 moved.error().message + "）");
    }

    ++done;
    if (progress) {
      progress("organizing", done, total);
    }
  }

  for (const OrganizeOperation& operation : summary.operations) {
    if (operation.state == OrganizeState::kNotAttempted) {
      ++summary.not_attempted;
    }
  }
  return summary;
}

JobState job_state_for_organize(const OrganizeSummary& summary) {
  // The rule, in one place so the router and the tests cannot drift:
  //   nothing attempted at all -> cancelled/failed, never success;
  //   some failures but some work done -> partial;
  //   cancelled -> cancelled;
  //   otherwise succeeded.
  if (summary.cancelled) {
    return summary.done > 0 ? JobState::kPartial : JobState::kCancelled;
  }
  if (summary.failed > 0) {
    return summary.done > 0 ? JobState::kPartial : JobState::kFailed;
  }
  if (summary.done == 0) {
    return JobState::kFailed;
  }
  return JobState::kSucceeded;
}

}  // namespace ccs::app

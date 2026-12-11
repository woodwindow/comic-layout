#include "ccs/app/export_services.h"
#include "ccs/app/print_plan.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <unordered_set>
#include <string>
#include <utility>
#include <vector>

#include "ccs/adapters/d2d_renderer.h"
#include "ccs/adapters/pdfium_pdf.h"
#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/file_output_service.h"
#include "ccs/core/layout.h"
#include "ccs/ports/image_encode.h"

namespace ccs::app {
namespace {

using adapters::win32::join_path;

core::Result<std::string> resolved_output_path(const std::string& path) {
  const auto absolute = adapters::win32::absolute_path(path, true);
  if (!absolute.ok()) {
    return absolute.error();
  }
  const auto wide = adapters::win32::to_wide(*absolute);
  if (!wide.ok()) {
    return wide.error();
  }
  std::error_code error;
  const auto resolved = std::filesystem::weakly_canonical(*wide, error);
  if (error) {
    return core::Error::make(core::ErrorCode::kUnsafePath, "无法确认目录的实际位置。", path);
  }
  return adapters::win32::to_utf8(resolved.native());
}

core::Result<void> check_output_location(const std::vector<std::string>& sources,
                                         const std::string& destination,
                                         bool forbid_nesting) {
  const auto target = resolved_output_path(destination);
  if (!target.ok()) {
    return target.error();
  }
  std::unordered_set<std::string> checked_directories;
  for (const std::string& source : sources) {
    const std::string directory = adapters::win32::parent_path(source);
    if (!checked_directories.insert(directory).second) {
      continue;
    }
    const auto input = resolved_output_path(directory.empty() ? "." : directory);
    if (!input.ok()) {
      return input.error();
    }
    const auto target_under_input = adapters::win32::is_same_or_under(*target, *input);
    const auto input_under_target = adapters::win32::is_same_or_under(*input, *target);
    if (!target_under_input.ok() || !input_under_target.ok()) {
      return core::Error::make(core::ErrorCode::kUnsafePath,
                               "无法确认输出目录与原稿目录的关系。", *input + " -> " + *target);
    }
    if ((forbid_nesting && (*target_under_input || *input_under_target)) ||
        (*target_under_input && *input_under_target)) {
      return core::Error::make(core::ErrorCode::kUnsafePath,
                               "输出目录与原稿目录重叠，请选择独立的输出目录。",
                               *input + " -> " + *target);
    }
  }
  return core::make_ok();
}

core::Error cancelled_error() {
  return core::Error::make(core::ErrorCode::kCancelled, "任务已取消。");
}

bool check_cancel(const CancelToken& cancel) { return cancel.is_cancelled(); }

// Copy one file into the staged output and record it.
//
// Uses hash verification, which is what the docs require before a copy is trusted: a copy
// that silently truncated would otherwise be indistinguishable from success.
core::Result<void> stage_copy(FileOutputService& output, const std::string& source,
                             const std::string& relative_name) {
  return output.note_copied(relative_name, source);
}

// Recode one image into the staged output as PNG.
core::Result<void> stage_image(FileOutputService& output, ports::IImageDecoder& decoder,
                              const std::string& source, const std::string& relative_name,
                              std::int32_t dpi) {
  ports::DecodeOptions options;
  options.apply_exif = true;
  const auto image = decoder.decode(source, options);
  if (!image.ok()) {
    return image.error();
  }
  ports::EncodeOptions encode;
  encode.format = ports::ImageFormat::kPng;
  encode.dpi = dpi;
  const std::string path = join_path(output.staging_path(), relative_name);
  const auto written = ports::write_image_file(path, *image, encode);
  if (!written.ok()) {
    return written.error();
  }
  return output.note_written(relative_name);
}

// An image source over the decoder, for the renderer.
class DecoderSource final : public ports::IImageSource {
 public:
  explicit DecoderSource(ports::IImageDecoder& decoder) : decoder_(decoder) {}
  [[nodiscard]] core::Result<ports::RgbaImage> fetch(const std::string& asset_id,
                                                     std::int32_t max_dimension) override {
    ports::DecodeOptions options;
    options.apply_exif = true;
    options.max_dimension = max_dimension;
    return decoder_.decode(asset_id, options);
  }

 private:
  ports::IImageDecoder& decoder_;
};

// Write bytes into the staged output and record them.
core::Result<void> stage_bytes(FileOutputService& output, const std::string& relative_name,
                              const std::string& content) {
  const std::string path = join_path(output.staging_path(), relative_name);
  const std::vector<std::uint8_t> bytes(content.begin(), content.end());
  const auto written = adapters::win32::write_file_atomic(path, bytes);
  if (!written.ok()) {
    return written.error();
  }
  return output.note_written(relative_name);
}

}  // namespace

core::Result<ExportSummary> export_sort(const SortExportRequest& request, ProgressSink progress,
                                       const CancelToken& cancel) {
  if (request.ordered_sources.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可导出的图片。");
  }

  const auto plan = plan_sort_export(request.ordered_sources, request.digits,
                                    request.start_number);
  if (!plan.ok()) {
    return plan.error();
  }
  auto sources = request.ordered_sources;
  if (request.separate_unselected) {
    sources.insert(sources.end(), request.unselected_sources.begin(), request.unselected_sources.end());
  }
  const auto location = check_output_location(sources, request.utf8_output_dir, false);
  if (!location.ok()) return location.error();

  FileOutputService output;
  const auto begun = output.begin(request.utf8_output_dir, "exportOrder");
  if (!begun.ok()) {
    return begun.error();
  }

  ExportSummary summary;
  const auto total = static_cast<std::int64_t>(sources.size());

  // Merge mode writes everything into one directory.  Separate mode writes the selected
  // and unselected groups into distinct subdirectories, each numbered from 1 -- the legacy
  // behaviour.
  struct Group {
    std::string prefix;  // "" or "勾选图片/" etc.
    const std::vector<std::string>* sources;
    std::int32_t start;
  };
  std::vector<Group> groups;
  if (request.separate_unselected) {
    groups.push_back({"勾选图片/", &plan->ordered_sources, request.start_number});
    groups.push_back({"未勾选图片/", &request.unselected_sources, request.start_number});
  } else {
    groups.push_back({"", &plan->ordered_sources, request.start_number});
  }

  std::int64_t done = 0;
  for (const Group& group : groups) {
    std::int32_t number = group.start;
    for (const std::string& source : *group.sources) {
      if (check_cancel(cancel)) {
        output.rollback();
        return cancelled_error();
      }
      if (!adapters::win32::is_file(source)) {
        output.rollback();
        return core::Error::make(core::ErrorCode::kAssetMissing, "图片已不存在。", source);
      }

      // Extension is preserved exactly (lowercased), matching the legacy export.
      std::string extension = adapters::win32::file_extension(source);
      std::transform(extension.begin(), extension.end(), extension.begin(),
                     [](unsigned char c) {
                       return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
                     });
      char buffer[32];
      std::snprintf(buffer, sizeof(buffer), "%0*d", static_cast<int>(std::max(1, request.digits)),
                    static_cast<int>(number));
      const std::string relative = group.prefix + buffer + extension;

      const auto copied = stage_copy(output, source, relative);
      if (!copied.ok()) {
        output.rollback();
        return copied.error();
      }
      summary.produced_names.push_back(relative);
      ++summary.pages_written;
      ++done;
      ++number;
      if (progress) {
        progress("copying", done, total);
      }
    }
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

core::Result<ExportSummary> export_selection(const SelectionExportRequest& request,
                                            ProgressSink progress, const CancelToken& cancel) {
  if (request.items.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可导出的图片。");
  }
  const auto plan = plan_selection_export(request.items);
  if (!plan.ok()) {
    return plan.error();
  }
  // A collision here means two sources would write the same output name.  Refuse rather
  // than overwrite, which is the documented reliability change.
  if (!plan->conflicts.empty()) {
    return core::Error::make(core::ErrorCode::kOutputConflict,
                             "输出文件名冲突，请先调整源文件名。",
                             "conflict=" + plan->conflicts.front());
  }
  std::vector<std::string> sources;
  sources.reserve(request.items.size());
  for (const auto& item : request.items) sources.push_back(item.full_path);
  const auto location = check_output_location(sources, request.utf8_output_dir, false);
  if (!location.ok()) return location.error();

  FileOutputService output;
  const auto begun = output.begin(request.utf8_output_dir, "exportSelection");
  if (!begun.ok()) {
    return begun.error();
  }

  ExportSummary summary;
  const auto total = static_cast<std::int64_t>(plan->copies.size());
  std::int64_t done = 0;
  for (const auto& [source, output_name] : plan->copies) {
    if (check_cancel(cancel)) {
      output.rollback();
      return cancelled_error();
    }
    if (!adapters::win32::is_file(source)) {
      output.rollback();
      return core::Error::make(core::ErrorCode::kAssetMissing, "图片已不存在。", source);
    }
    const auto copied = stage_copy(output, source, output_name);
    if (!copied.ok()) {
      output.rollback();
      return copied.error();
    }
    summary.produced_names.push_back(output_name);
    ++summary.pages_written;
    ++done;
    if (progress) {
      progress("copying", done, total);
    }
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

core::Result<std::pair<std::int32_t, std::int32_t>> probe_split_dimensions(
    const std::string& path, bool batch_compatible) {
  adapters::WicImageDecoder decoder;
  const auto info = decoder.probe(path);
  if (!info.ok()) return info.error();
  if (batch_compatible && info->orientation >= ports::ExifOrientation::kTranspose) {
    return std::make_pair(info->height, info->width);
  }
  return std::make_pair(info->width, info->height);
}

core::Result<ExportSummary> export_split(const SplitExportRequest& request, ProgressSink progress,
                                        const CancelToken& cancel) {
  if (request.items.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可分割的图片。");
  }
  // Batch compatibility pins the direction to left _01 / right _02, matching the legacy
  // batch pipeline which had no direction switch.
  const SplitDirection direction =
      request.batch_compatible ? SplitDirection::kJapanese : request.direction;

  const auto decisions = plan_split(request.items, direction);
  if (!decisions.ok()) {
    return decisions.error();
  }
  std::vector<std::string> sources;
  sources.reserve(request.items.size());
  for (const auto& item : request.items) sources.push_back(item.source_path);
  const auto location = check_output_location(sources, request.utf8_output_dir, false);
  if (!location.ok()) return location.error();

  FileOutputService output;
  const auto begun = output.begin(request.utf8_output_dir, "splitImages");
  if (!begun.ok()) {
    return begun.error();
  }

  adapters::WicImageDecoder decoder;
  ExportSummary summary;
  const auto total = static_cast<std::int64_t>(decisions->size());
  std::int64_t done = 0;

  for (const SplitDecision& decision : *decisions) {
    if (check_cancel(cancel)) {
      output.rollback();
      return cancelled_error();
    }

    if (!decision.split) {
      // Non-landscape: copy the original bytes, never re-encode.  The docs are explicit
      // that non-landscape images are copied as-is.
      const auto copied = stage_copy(output, decision.source_path, decision.copy_output_name);
      if (!copied.ok()) {
        output.rollback();
        return copied.error();
      }
      summary.produced_names.push_back(decision.copy_output_name);
      ++summary.pages_written;
    } else {
      // Landscape: decode once and crop both halves in the planned orientation.
      ports::DecodeOptions decode_options;
      decode_options.apply_exif = !request.batch_compatible;
      const auto image = decoder.decode(decision.source_path, decode_options);
      if (!image.ok()) {
        output.rollback();
        return image.error();
      }

      const std::int32_t width = image->width;
      const std::int32_t height = image->height;
      const std::int32_t mid = width / 2;
      if (width <= height || mid != decision.mid_x) {
        output.rollback();
        return core::Error::make(core::ErrorCode::kSourceChanged,
                                 "图片尺寸已变化，请重新扫描。", decision.source_path);
      }

      auto crop_half = [&](std::int32_t x0, std::int32_t crop_width) {
        ports::RgbaImage half;
        half.width = crop_width;
        half.height = height;
        half.has_alpha = image->has_alpha;
        half.pixels.resize(half.byte_size());
        for (std::int32_t y = 0; y < height; ++y) {
          const std::size_t source_offset =
              (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x0)) * 4;
          const std::size_t target_offset =
              (static_cast<std::size_t>(y) * crop_width) * 4;
          const std::size_t row_bytes = static_cast<std::size_t>(crop_width) * 4;
          std::copy_n(image->pixels.begin() + static_cast<std::ptrdiff_t>(source_offset),
                      row_bytes,
                      half.pixels.begin() + static_cast<std::ptrdiff_t>(target_offset));
        }
        return half;
      };

      const ports::RgbaImage left = crop_half(0, mid);
      const ports::RgbaImage right = crop_half(mid, width - mid);

      auto first = std::make_pair(decision.left_output_name, &left);
      auto second = std::make_pair(decision.right_output_name, &right);
      if (direction == SplitDirection::kChinese) std::swap(first, second);

      ports::EncodeOptions encode;
      const auto extension = adapters::win32::file_extension(first.first);
      encode.format = extension == ".jpg" || extension == ".jpeg"
                          ? ports::ImageFormat::kJpeg
                          : ports::ImageFormat::kPng;
      encode.dpi = 300;

      for (const auto& [name, half] : {first, second}) {
        const std::string path = join_path(output.staging_path(), name);
        const auto written = ports::write_image_file(path, *half, encode);
        if (!written.ok()) {
          output.rollback();
          return written.error();
        }
        const auto noted = output.note_written(name);
        if (!noted.ok()) {
          output.rollback();
          return noted.error();
        }
        summary.produced_names.push_back(name);
        ++summary.pages_written;
      }
    }

    ++done;
    if (progress) {
      progress("splitting", done, total);
    }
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

core::Result<ImageSourceStamp> capture_image_stamp(const std::string& path) {
  const auto stat = adapters::win32::stat_path(path);
  if (!stat.ok() || stat->is_directory) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "图片已不存在。", path);
  }
  return ImageSourceStamp{stat->size_bytes, stat->modified_ticks, stat->created_ticks};
}

core::Result<void> verify_image_stamp(const std::string& path, const ImageSourceStamp& expected) {
  const auto current = capture_image_stamp(path);
  if (!current.ok()) {
    return current.error();
  }
  if (*current != expected) {
    return core::Error::make(core::ErrorCode::kStaleVersion,
                             "图片在生成计划后已变化，请重新排页。", path, true);
  }
  return core::make_ok();
}

core::Result<CollageExportSummary> export_collage(const CollageExportRequest& request,
                                                ProgressSink progress,
                                                const CancelToken& cancel) {
  if (request.asset_paths.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可导出的拼贴页面。");
  }
  if (!request.source_stamps.empty() && request.source_stamps.size() != request.asset_paths.size()) {
    return core::Error::make(core::ErrorCode::kInternalError, "输出计划的原稿快照不完整。");
  }
  for (std::size_t i = 0; i < request.asset_paths.size(); ++i) {
    const std::string& path = request.asset_paths[i];
    if (request.source_stamps.empty()) {
      if (!adapters::win32::is_file(path)) {
        return core::Error::make(core::ErrorCode::kAssetMissing, "图片已不存在。", path);
      }
    } else {
      const auto checked = verify_image_stamp(path, request.source_stamps.at(i));
      if (!checked.ok()) {
        return checked.error();
      }
    }
  }

  const auto distinct_output = check_output_location(request.asset_paths, request.utf8_output_dir, true);
  if (!distinct_output.ok()) {
    return distinct_output.error();
  }
  const core::ImpositionOptions options{request.batch_compatible, request.page_options};
  const auto imposition = request.imposition.has_value()
      ? core::Result<core::ImpositionResult>(*request.imposition)
      : core::build_imposition(request.asset_paths, request.recipe, options);
  if (!imposition.ok()) {
    return imposition.error();
  }
  if (imposition->canvases.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可导出的拼贴页面。");
  }

  FileOutputService output;
  // The manifest records which plan produced these files, and the staging/backup directory
  // names carry the same tag. That is what makes "this directory came from the plan the
  // user previewed" checkable after the fact instead of assumed.
  static std::atomic_uint64_t run_sequence{0};
  const std::string plan_tag = request.plan_id.empty()
      ? std::string("exportCollage")
      : "exportCollage." + request.plan_id + ".v" + std::to_string(request.plan_version);
  const std::string run_tag = plan_tag + ".run" + std::to_string(++run_sequence);
  const auto begun = output.begin(request.utf8_output_dir, run_tag);
  if (!begun.ok()) {
    return begun.error();
  }

  CollageExportSummary result;
  result.canvas_count = static_cast<std::int32_t>(imposition->canvases.size());
  // The serial mapping is built from the entry item order, not the visual left/right.
  result.serial_mapping_json =
      core::build_serial_mapping(request.asset_paths, *imposition, request.recipe.orientation)
          .to_json();

  adapters::WicImageDecoder decoder;
  DecoderSource source(decoder);
  adapters::D2DRenderer renderer;

  const auto total = static_cast<std::int64_t>(imposition->canvases.size());
  for (const core::PlanWarning& warning : imposition->warnings) {
    result.summary.warnings.push_back(warning.message);
  }

  for (std::size_t index = 0; index < imposition->canvases.size(); ++index) {
    if (check_cancel(cancel)) {
      output.rollback();
      return cancelled_error();
    }
    const core::CanvasEntry& canvas = imposition->canvases[index];

    // Probe the real dimensions of every non-blank page.
    std::vector<core::AssetSize> sizes;
    for (const core::LogicalPage& page : canvas.pages) {
      if (page.is_blank()) {
        continue;
      }
      const auto info = decoder.probe(page.asset_id);
      if (!info.ok()) {
        output.rollback();
        return info.error();
      }
      core::AssetSize size;
      size.asset_id = page.asset_id;
      size.width = info->width;
      size.height = info->height;
      sizes.push_back(size);
    }

    // Render at full resolution unless a reduced edge was requested.
    std::int32_t render_w = 0;
    std::int32_t render_h = 0;
    if (request.render_long_edge > 0) {
      const auto provisional = core::plan_canvas(canvas, request.recipe, sizes);
      if (!provisional.ok()) {
        output.rollback();
        return provisional.error();
      }
      const std::int32_t longest =
          std::max(provisional->canvas_width, provisional->canvas_height);
      if (longest > request.render_long_edge) {
        const double ratio = static_cast<double>(request.render_long_edge) /
                             static_cast<double>(longest);
        render_w = std::max<std::int32_t>(
            1, static_cast<std::int32_t>(provisional->canvas_width * ratio));
        render_h = std::max<std::int32_t>(
            1, static_cast<std::int32_t>(provisional->canvas_height * ratio));
      }
    }

    const auto layout = core::plan_canvas(canvas, request.recipe, sizes, render_w, render_h);
    if (!layout.ok()) {
      output.rollback();
      return layout.error();
    }

    ports::FontRequest font;
    font.path = request.recipe.font_path;
    font.size_px = layout->font_size_px;
    auto rendered = renderer.render_canvas(*layout, source, font);
    if (!rendered.ok()) {
      output.rollback();
      return rendered.error();
    }
    for (const ports::RenderWarning& warning : rendered->warnings) {
      result.summary.warnings.push_back(warning.message);
    }

    // Guides are preview-only.  The export path never calls draw_guides, which is why a
    // reference line can never reach a printed page.

    const std::string file_name = core::export_file_name(request.recipe, index);
    const std::string group = core::print_group_dir(request.recipe, canvas, index);
    const std::string relative =
        group.empty() ? file_name : (group + "/" + file_name);
    if (!group.empty() &&
        std::find(result.group_dirs_written.begin(), result.group_dirs_written.end(), group) ==
            result.group_dirs_written.end()) {
      result.group_dirs_written.push_back(group);
    }

    ports::EncodeOptions encode;
    encode.format = ports::ImageFormat::kPng;
    // Both collage versions use the fixed 300-DPI canvas and store the selected
    // DPI in PNG metadata. The paper dimensions remain part of the print plan.
    encode.dpi = request.recipe.dpi;

    const std::string path = join_path(output.staging_path(), relative);
    const auto written = ports::write_image_file(path, rendered->image, encode);
    if (!written.ok()) {
      output.rollback();
      return written.error();
    }
    const auto noted = output.note_written(relative);
    if (!noted.ok()) {
      output.rollback();
      return noted.error();
    }
    result.summary.produced_names.push_back(relative);
    ++result.summary.pages_written;

    if (progress) {
      progress("rendering", static_cast<std::int64_t>(index) + 1, total);
    }
  }

  // serial_number.json is part of the legacy contract.
  const auto serial = stage_bytes(output, "serial_number.json", result.serial_mapping_json);
  if (!serial.ok()) {
    output.rollback();
    return serial.error();
  }
  result.summary.produced_names.push_back("serial_number.json");

  if (request.recipe.imposition_version == core::ImpositionVersion::kCorrected) {
    auto plan = print_plan_json(*imposition, request.recipe, request.asset_paths.size());
    if (!request.plan_id.empty()) {
      plan["planId"] = request.plan_id;
      plan["planVersion"] = request.plan_version;
    }
    const auto staged = stage_bytes(output, "print_plan.json", plan.dump(2));
    if (!staged.ok()) {
      output.rollback();
      return staged.error();
    }
    result.summary.produced_names.push_back("print_plan.json");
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
  return result;
}

core::Result<ExportSummary> export_images_to_pdf(const ImagesToPdfRequest& request,
                                                ProgressSink progress,
                                                const CancelToken& cancel) {
  if (request.image_paths.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "文件夹中没有图片。");
  }

  adapters::WicImageDecoder decoder;
  std::vector<ports::PdfPageInput> pages;
  pages.reserve(request.image_paths.size());

  const auto total = static_cast<std::int64_t>(request.image_paths.size());
  std::int64_t done = 0;
  for (const std::string& path : request.image_paths) {
    if (check_cancel(cancel)) {
      return cancelled_error();
    }
    if (!adapters::win32::is_file(path)) {
      return core::Error::make(core::ErrorCode::kAssetMissing, "图片已不存在。", path);
    }
    // Document page size comes from the FIRST image's DPI (legacy behaviour), so the probe
    // result is recorded per page but only the first is used for geometry.
    const auto info = decoder.probe(path);
    ports::DecodeOptions options;
    options.apply_exif = true;
    const auto image = decoder.decode(path, options);
    if (!image.ok()) {
      return image.error();
    }
    ports::PdfPageInput input;
    input.image = *image;
    input.dpi = (info.ok() && info->has_dpi && info->dpi_x > 1.0) ? info->dpi_x : request.fallback_dpi;
    pages.push_back(std::move(input));
    ++done;
    if (progress) {
      progress("reading", done, total);
    }
  }

  // Write through a staging session so a partial PDF never appears complete.
  const std::string directory = adapters::win32::parent_path(request.utf8_output_file);
  FileOutputService output;
  const auto policy = request.merge_into_target ? ports::ExistingTargetPolicy::kMergeIntoTarget
                                                : ports::ExistingTargetPolicy::kBackupWholeTarget;
  const auto begun = output.begin(directory.empty() ? "." : directory, "imagesToPdf", policy);
  if (!begun.ok()) {
    return begun.error();
  }

  const std::string relative = adapters::win32::file_name(request.utf8_output_file);
  const std::string staged = join_path(output.staging_path(), relative);

  adapters::PdfiumPdf pdf;
  ports::ImageToPdfOptions options;
  options.fallback_dpi = request.fallback_dpi;
  const auto created = pdf.images_to_pdf(pages, staged, options);
  if (!created.ok()) {
    output.rollback();
    return created.error();
  }
  const auto noted = output.note_written(relative);
  if (!noted.ok()) {
    output.rollback();
    return noted.error();
  }

  ExportSummary summary;
  summary.produced_names.push_back(relative);
  summary.pages_written = static_cast<std::int32_t>(pages.size());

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

namespace {

// Collects rendered PDF pages into a staged output directory.
class StagingPdfSink final : public ports::IPdfPageSink {
 public:
  StagingPdfSink(FileOutputService& output, bool stem_prefixed, std::string stem, int dpi)
      : output_(output), stem_prefixed_(stem_prefixed), stem_(std::move(stem)), dpi_(dpi) {}

  [[nodiscard]] core::Result<void> on_page(const ports::RenderedPdfPage& page) override {
    const std::string name = ports::pdf_page_file_name(
        stem_prefixed_ ? ports::PdfPageNaming::kStemPrefixed : ports::PdfPageNaming::kSequential,
        stem_, page.page_index);
    ports::EncodeOptions encode;
    encode.format = ports::ImageFormat::kPng;
    encode.dpi = dpi_;
    const std::string path = join_path(output_.staging_path(), name);
    const auto written = ports::write_image_file(path, page.image, encode);
    if (!written.ok()) {
      return written.error();
    }
    const auto noted = output_.note_written(name);
    if (!noted.ok()) {
      return noted.error();
    }
    names_.push_back(name);
    return core::make_ok();
  }

  [[nodiscard]] const std::vector<std::string>& names() const { return names_; }

 private:
  FileOutputService& output_;
  bool stem_prefixed_;
  std::string stem_;
  int dpi_;
  std::vector<std::string> names_;
};

}  // namespace

core::Result<ExportSummary> export_pdf_to_images(const PdfToImagesRequest& request,
                                                ProgressSink progress,
                                                const CancelToken& cancel) {
  if (!adapters::win32::is_file(request.utf8_pdf_path)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "PDF 文件不存在。",
                             request.utf8_pdf_path);
  }
  if (request.dpi <= 0) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "DPI 必须为正数。");
  }

  FileOutputService output;
  const auto policy = request.merge_into_target ? ports::ExistingTargetPolicy::kMergeIntoTarget
                                                : ports::ExistingTargetPolicy::kBackupWholeTarget;
  const auto begun = output.begin(request.utf8_output_dir, "pdfToImages", policy);
  if (!begun.ok()) {
    return begun.error();
  }

  const std::string stem = adapters::win32::file_stem(request.utf8_pdf_path);
  StagingPdfSink sink(output, request.stem_prefixed, stem, request.dpi);

  if (progress) {
    progress("rendering", 0, -1);  // total unknown until the document is opened
  }

  adapters::PdfiumPdf pdf;
  // Pages are written and released one at a time inside the adapter, so peak memory is one
  // page rather than the whole document.
  const auto rendered = pdf.pdf_to_images(request.utf8_pdf_path, request.dpi, sink);
  if (!rendered.ok()) {
    output.rollback();
    return rendered.error();
  }
  if (sink.names().empty()) {
    output.rollback();
    return core::Error::make(core::ErrorCode::kPdfError, "PDF 没有可导出的页面。",
                             request.utf8_pdf_path);
  }
  if (check_cancel(cancel)) {
    output.rollback();
    return cancelled_error();
  }

  ExportSummary summary;
  summary.produced_names = sink.names();
  summary.pages_written = static_cast<std::int32_t>(sink.names().size());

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

}  // namespace ccs::app

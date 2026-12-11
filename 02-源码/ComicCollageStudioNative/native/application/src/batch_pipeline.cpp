#include "ccs/app/batch_pipeline.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/cover_and_organize.h"
#include "ccs/app/export_services.h"
#include "ccs/core/layout.h"

namespace ccs::app {
namespace {

using adapters::win32::join_path;

constexpr const char* kOriginalFolder = "原文件";

core::Error cancelled_error() {
  return core::Error::make(core::ErrorCode::kCancelled, "任务已取消。");
}

// The legacy layout: each book is a folder containing 原文件.
std::string original_dir(const std::string& book) {
  return join_path(book, kOriginalFolder);
}

// Collect the image files in a directory, natural-ordered, using the general scan policy.
std::vector<std::string> images_in(const std::string& directory) {
  std::vector<std::string> result;
  const auto entries = adapters::win32::list_directory_entries(directory);
  if (!entries.ok()) {
    return result;
  }
  std::vector<core::ScannedFile> files;
  std::uint32_t sequence = 0;
  for (const std::string& name : *entries) {
    const std::string full = join_path(directory, name);
    if (!adapters::win32::is_file(full)) {
      continue;
    }
    if (!core::scan_accepts_name(core::ScanPolicy::kGeneralNatural, name)) {
      continue;
    }
    core::ScannedFile file;
    file.relative_name = name;
    file.full_path = full;
    file.sequence = sequence++;
    files.push_back(std::move(file));
  }
  files = core::sort_scanned_files(core::ScanPolicy::kGeneralNatural, std::move(files));
  for (const core::ScannedFile& file : files) {
    result.push_back(file.full_path);
  }
  return result;
}

std::vector<std::string> pdfs_in(const std::string& directory) {
  std::vector<std::string> result;
  const auto entries = adapters::win32::list_directory_entries(directory);
  if (!entries.ok()) {
    return result;
  }
  for (const std::string& name : *entries) {
    const std::string full = join_path(directory, name);
    if (!adapters::win32::is_file(full)) {
      continue;
    }
    std::string extension = adapters::win32::file_extension(name);
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
    if (extension == ".pdf") {
      result.push_back(full);
    }
  }
  std::sort(result.begin(), result.end());
  return result;
}

bool legacy_batch(const PipelineOptions& options) {
  return options.batch_compatible &&
         options.collage.imposition_version == core::ImpositionVersion::kLegacy;
}

SplitDirection split_direction(const PipelineOptions& options) {
  return legacy_batch(options) || options.collage.reading_mode == core::ReadingMode::kJapanese
      ? SplitDirection::kJapanese : SplitDirection::kChinese;
}

std::string step_output_folder(const std::string& book, std::size_t index) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%02zu", index);
  return join_path(book, buffer);
}

core::Result<std::string> preserve_step_directory(const std::string& source,
                                                   const char* reason) {
  if (!adapters::win32::exists(source)) {
    return std::string();
  }
  const auto reparse = adapters::win32::is_reparse_point(source);
  if (!adapters::win32::is_directory(source) || !reparse.ok() || *reparse) {
    return core::Error::make(core::ErrorCode::kUnsafePath, "批处理步骤目录无法安全备份。", source);
  }
  for (std::uint32_t index = 1; index < 10000; ++index) {
    const std::string saved = source + ".ccs-" + reason + "-" + std::to_string(index);
    if (adapters::win32::exists(saved)) {
      continue;
    }
    const auto moved = adapters::win32::rename_path(source, saved);
    if (!moved.ok()) {
      return moved.error();
    }
    return saved;
  }
  return core::Error::make(core::ErrorCode::kOutputConflict, "没有可用的批处理备份目录。", source);
}

core::Result<std::vector<SplitItem>> probe_batch_split(
    const std::vector<std::string>& paths, const PipelineOptions& options) {
  std::vector<SplitItem> items;
  items.reserve(paths.size());
  for (const std::string& path : paths) {
    const auto dimensions = probe_split_dimensions(path, legacy_batch(options));
    if (!dimensions.ok()) {
      return dimensions.error();
    }
    items.push_back(SplitItem{path, dimensions->first, dimensions->second});
  }
  return items;
}

struct PlannedImages {
  std::vector<std::string> paths;
  std::vector<core::AssetSize> sizes;
  std::vector<core::PageOptions> split_options;
};

core::Result<PlannedImages> predict_split_images(const std::vector<SplitItem>& items,
                                                   const std::string& destination,
                                                   SplitDirection direction) {
  const auto split = plan_split(items, direction);
  if (!split.ok()) {
    return split.error();
  }
  PlannedImages output;
  for (std::size_t i = 0; i < split->size(); ++i) {
    const SplitDecision& decision = (*split)[i];
    const SplitItem& item = items[i];
    auto add = [&](const std::string& name, std::int32_t width, core::SplitPart part) {
      std::string path = join_path(destination, name);
      output.paths.push_back(path);
      output.sizes.push_back({std::move(path), width, item.height});
      if (part != core::SplitPart::kNone) {
        core::PageOptions option;
        option.source_index = static_cast<std::int32_t>(output.paths.size());
        option.split_part = part;
        output.split_options.push_back(option);
      }
    };
    if (!decision.split) {
      add(decision.copy_output_name, item.width, core::SplitPart::kNone);
    } else if (direction == SplitDirection::kJapanese) {
      add(decision.left_output_name, decision.mid_x, core::SplitPart::kLeft);
      add(decision.right_output_name, item.width - decision.mid_x, core::SplitPart::kRight);
    } else {
      add(decision.right_output_name, item.width - decision.mid_x, core::SplitPart::kRight);
      add(decision.left_output_name, decision.mid_x, core::SplitPart::kLeft);
    }
  }
  return output;
}

core::ImpositionOptions batch_print_options(const PipelineOptions& options,
                                               std::vector<core::PageOptions> split_options) {
  for (const core::PageOptions& explicit_option : options.page_options) {
    const auto found = std::ranges::find(split_options, explicit_option.source_index,
                                        &core::PageOptions::source_index);
    if (found == split_options.end()) {
      split_options.push_back(explicit_option);
    } else {
      auto option = explicit_option;
      if (option.split_part == core::SplitPart::kNone) {
        option.split_part = found->split_part;
      }
      *found = option;
    }
  }
  return {legacy_batch(options), std::move(split_options)};
}

core::Result<std::vector<std::string>> selected_books(
    const std::string& root, const PipelineOptions& options) {
  auto books = list_batch_books(root);
  if (!books.ok() || !options.book_paths.has_value()) {
    return books;
  }
  if (options.book_paths->empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有选择要处理的书。");
  }
  std::vector<std::string> selected;
  for (const std::string& path : *options.book_paths) {
    const auto key = adapters::win32::canonical_key(path);
    const auto found = std::ranges::find_if(*books, [&](const std::string& book) {
      const auto book_key = adapters::win32::canonical_key(book);
      return key.ok() && book_key.ok() && *key == *book_key;
    });
    if (found == books->end()) {
      return core::Error::make(core::ErrorCode::kInvalidArgument,
                               "选中的路径不属于批处理根目录下的书。", path);
    }
    if (std::ranges::find(selected, *found) == selected.end()) {
      selected.push_back(*found);
    }
  }
  return selected;
}

}  // namespace

const char* artifact_type_name(ArtifactType type) noexcept {
  switch (type) {
    case ArtifactType::kImageSet:
      return "imageSet";
    case ArtifactType::kGroupedImageSet:
      return "groupedImageSet";
    case ArtifactType::kPdfSet:
      return "pdfSet";
    case ArtifactType::kOrganizedSet:
      return "organizedSet";
  }
  return "imageSet";
}

const char* batch_operation_id(BatchOperation operation) noexcept {
  switch (operation) {
    case BatchOperation::kSplit:
      return "split";
    case BatchOperation::kComic:
      return "comic";
    case BatchOperation::kPdf:
      return "pdf";
    case BatchOperation::kFinal:
      return "final";
    case BatchOperation::kPdfToImg:
      return "pdf_to_img";
  }
  return "split";
}

const char* batch_operation_label(BatchOperation operation) noexcept {
  switch (operation) {
    case BatchOperation::kSplit:
      return "分割图片";
    case BatchOperation::kComic:
      return "拼贴图片";
    case BatchOperation::kPdf:
      return "PDF生成";
    case BatchOperation::kFinal:
      return "最终整理";
    case BatchOperation::kPdfToImg:
      return "PDF导出图片";
  }
  return "分割图片";
}

bool parse_batch_operation(const std::string& id, BatchOperation& out) noexcept {
  // Accept both the stable ids and the legacy Chinese labels, because a migrated config
  // may contain either.
  if (id == "split" || id == "分割图片") {
    out = BatchOperation::kSplit;
    return true;
  }
  if (id == "comic" || id == "拼贴图片") {
    out = BatchOperation::kComic;
    return true;
  }
  if (id == "pdf" || id == "PDF生成") {
    out = BatchOperation::kPdf;
    return true;
  }
  if (id == "final" || id == "最终整理") {
    out = BatchOperation::kFinal;
    return true;
  }
  if (id == "pdf_to_img" || id == "PDF导出图片") {
    out = BatchOperation::kPdfToImg;
    return true;
  }
  return false;
}

const StepContract& step_contract(BatchOperation operation) {
  // The type contracts encode what the legacy pipeline implicitly assumed:
  //   split     images -> images
  //   comic     images -> images (canvases), or grouped images for single-page printing
  //   pdf       images or grouped images -> PDFs
  //   pdf_to_img PDFs -> images
  //   final     terminal: consumes whatever is there and organises it
  static const StepContract kSplit{BatchOperation::kSplit,
                                   {ArtifactType::kImageSet, ArtifactType::kGroupedImageSet},
                                   ArtifactType::kImageSet, false};
  static const StepContract kComic{BatchOperation::kComic,
                                   {ArtifactType::kImageSet},
                                   ArtifactType::kGroupedImageSet, false};
  static const StepContract kPdf{BatchOperation::kPdf,
                                 {ArtifactType::kImageSet, ArtifactType::kGroupedImageSet},
                                 ArtifactType::kPdfSet, false};
  static const StepContract kPdfToImg{BatchOperation::kPdfToImg,
                                      {ArtifactType::kPdfSet},
                                      ArtifactType::kImageSet, false};
  static const StepContract kFinal{BatchOperation::kFinal,
                                   {ArtifactType::kImageSet, ArtifactType::kGroupedImageSet,
                                    ArtifactType::kPdfSet},
                                   ArtifactType::kOrganizedSet, true};

  switch (operation) {
    case BatchOperation::kSplit:
      return kSplit;
    case BatchOperation::kComic:
      return kComic;
    case BatchOperation::kPdf:
      return kPdf;
    case BatchOperation::kPdfToImg:
      return kPdfToImg;
    case BatchOperation::kFinal:
      return kFinal;
  }
  return kSplit;
}

ArtifactType pipeline_output_type(BatchOperation operation, core::PrintOrder collage_order) {
  if (operation == BatchOperation::kComic && collage_order != core::PrintOrder::kSinglePage) {
    return ArtifactType::kImageSet;
  }
  return step_contract(operation).produces;
}

PipelineValidation validate_pipeline(const std::vector<PipelineStep>& steps,
                                     core::PrintOrder collage_order) {
  PipelineValidation validation;
  if (steps.empty()) {
    validation.problems.push_back("没有配置任何批处理步骤。");
    return validation;
  }

  for (std::size_t index = 0; index < steps.size(); ++index) {
    const StepContract& contract = step_contract(steps[index].operation);
    if (contract.terminal && index + 1 != steps.size()) {
      validation.problems.push_back(
          std::string("「") + batch_operation_label(steps[index].operation) +
          "」是终结步骤，后面不能再有其他步骤。");
    }
  }

  // Type check the chain: step 0 consumes 原文件 as an imageSet, each later step must
  // accept whatever the previous one produced.  Doing this before running means an
  // impossible pipeline never touches the filesystem.
  ArtifactType flowing = ArtifactType::kImageSet;
  for (std::size_t index = 0; index < steps.size(); ++index) {
    const StepContract& contract = step_contract(steps[index].operation);
    const bool accepts =
        std::find(contract.accepts.begin(), contract.accepts.end(), flowing) !=
        contract.accepts.end();
    if (!accepts) {
      validation.type_mismatch = true;
      validation.problems.push_back(
          std::string("第 ") + std::to_string(index) + " 步「" +
          batch_operation_label(steps[index].operation) + "」不接受 " +
          artifact_type_name(flowing) + " 输入。");
    }
    flowing = pipeline_output_type(steps[index].operation, collage_order);
  }

  validation.ok = validation.problems.empty();
  return validation;
}

core::Result<std::vector<std::string>> list_batch_books(const std::string& utf8_batch_root) {
  if (!adapters::win32::is_directory(utf8_batch_root)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "批处理根目录不存在。",
                             utf8_batch_root);
  }
  const auto absolute = adapters::win32::absolute_path(utf8_batch_root, false);
  if (!absolute.ok()) {
    return absolute.error();
  }
  const auto entries = adapters::win32::list_directory_entries(*absolute);
  if (!entries.ok()) {
    return entries.error();
  }
  std::vector<std::string> books;
  for (const std::string& name : *entries) {
    const std::string full = join_path(*absolute, name);
    if (adapters::win32::is_directory(full) && adapters::win32::is_directory(original_dir(full))) {
      const auto book_link = adapters::win32::is_reparse_point(full);
      const auto originals_link = adapters::win32::is_reparse_point(original_dir(full));
      if (book_link.ok() && !*book_link && originals_link.ok() && !*originals_link) {
        books.push_back(full);
      }
    }
  }
  std::sort(books.begin(), books.end());
  return books;
}

core::Result<std::vector<BookPreflight>> preflight_books(
    const std::string& root, const std::vector<PipelineStep>& steps, const PipelineOptions& options) {
  const auto books = selected_books(root, options);
  if (!books.ok()) {
    return books.error();
  }
  std::vector<BookPreflight> results;
  const bool has_print_stage = validate_pipeline(steps, options.collage.print_order).ok &&
      std::ranges::any_of(steps, [](const PipelineStep& step) {
        return step.operation == BatchOperation::kComic;
      });
  adapters::WicImageDecoder decoder;
  for (const std::string& book : *books) {
    BookPreflight row;
    row.path = book;
    PlannedImages images;
    images.paths = images_in(original_dir(book));
    row.image_count = images.paths.size();
    if (!has_print_stage) {
      results.push_back(std::move(row));
      continue;
    }
    core::Error error;
    if (images.paths.empty()) {
      error = core::Error::make(core::ErrorCode::kAssetMissing, "「原文件」中没有图片。");
    }
    for (const std::string& path : images.paths) {
      const auto info = decoder.probe(path);
      if (!info.ok()) {
        error = info.error();
        break;
      }
      images.sizes.push_back({path, info->width, info->height});
    }

    bool deferred = false;
    for (std::size_t index = 0; index < steps.size(); ++index) {
      const BatchOperation operation = steps[index].operation;
      if (operation == BatchOperation::kComic) {
        PrintStageCheck check;
        check.step_index = index;
        check.source_count = images.paths.size();
        if (error.code != core::ErrorCode::kNone) {
          check.error = error;
        } else if (!deferred) {
          auto planned = core::build_imposition(images.paths, options.collage,
              batch_print_options(options, images.split_options));
          if (!planned.ok()) {
            check.error = planned.error();
            error = check.error;
          } else if (planned->canvases.empty()) {
            error = core::Error::make(core::ErrorCode::kInvalidArgument, "排页计划没有可打印的面。");
            check.error = error;
          } else {
            std::unordered_map<std::string_view, const core::AssetSize*> sizes;
            sizes.reserve(images.sizes.size());
            for (const core::AssetSize& size : images.sizes) {
              sizes.emplace(size.asset_id, &size);
            }
            for (const core::CanvasEntry& canvas : planned->canvases) {
              std::vector<core::AssetSize> canvas_sizes;
              for (const core::LogicalPage& page : canvas.pages) {
                if (const auto found = sizes.find(page.asset_id); found != sizes.end()) {
                  canvas_sizes.push_back(*found->second);
                }
              }
              const auto layout = core::plan_canvas(canvas, options.collage, canvas_sizes);
              if (!layout.ok()) {
                check.error = layout.error();
                error = check.error;
                break;
              }
            }
            if (check.error.code == core::ErrorCode::kNone) {
              const auto size = core::imposition_canvas_px(options.collage);
              const std::string folder = step_output_folder(book, index);
              images = PlannedImages{};
              for (std::size_t i = 0; i < planned->canvases.size(); ++i) {
                const std::string group = core::print_group_dir(options.collage, planned->canvases[i], i);
                const std::string path = join_path(group.empty() ? folder : join_path(folder, group),
                                                   core::export_file_name(options.collage, i));
                images.paths.push_back(path);
                images.sizes.push_back({path, size.width, size.height});
              }
              check.plan = std::move(*planned);
            }
          }
        }
        row.print_stages.push_back(std::move(check));
      } else if (operation == BatchOperation::kSplit && !deferred &&
                 error.code == core::ErrorCode::kNone) {
        std::vector<SplitItem> items;
        if (index == 0 && legacy_batch(options)) {
          auto probed = probe_batch_split(images.paths, options);
          if (!probed.ok()) {
            error = probed.error();
            continue;
          }
          items = std::move(*probed);
        } else {
          for (const core::AssetSize& size : images.sizes) {
            items.push_back({size.asset_id, size.width, size.height});
          }
        }
        auto predicted = predict_split_images(items, step_output_folder(book, index),
                                              split_direction(options));
        if (predicted.ok()) {
          if (index == 0 && legacy_batch(options)) {
            for (core::AssetSize& size : predicted->sizes) {
              const auto copied = std::ranges::find_if(images.sizes, [&](const core::AssetSize& input) {
                return adapters::win32::file_name(input.asset_id) ==
                       adapters::win32::file_name(size.asset_id);
              });
              if (copied != images.sizes.end()) {
                size.width = copied->width;
                size.height = copied->height;
              }
            }
          }
          images = std::move(*predicted);
        } else {
          error = predicted.error();
        }
      } else if (operation == BatchOperation::kPdfToImg) {
        deferred = true;
        images = PlannedImages{};
      }
    }
    results.push_back(std::move(row));
  }
  return results;
}

core::Result<PipelineSummary> run_pipeline(const std::string& utf8_batch_root,
                                          const std::vector<PipelineStep>& steps,
                                          const PipelineOptions& options, ProgressSink progress,
                                          const CancelToken& cancel) {
  const auto validation = validate_pipeline(steps, options.collage.print_order);
  if (!validation.ok) {
    std::string message = "批处理步骤配置无效：";
    for (std::size_t index = 0; index < validation.problems.size(); ++index) {
      if (index != 0) {
        message += "；";
      }
      message += validation.problems[index];
    }
    return core::Error::make(core::ErrorCode::kInvalidArgument, message);
  }

  const auto books = selected_books(utf8_batch_root, options);
  if (!books.ok()) {
    return books.error();
  }
  if (books->empty()) {
    return core::Error::make(core::ErrorCode::kAssetMissing,
                             "批处理目录下没有包含「原文件」的子文件夹。", utf8_batch_root);
  }

  PipelineSummary summary;
  const auto total_steps = static_cast<std::int64_t>(books->size() * steps.size());
  std::int64_t completed = 0;

  for (const std::string& book : *books) {
    if (cancel.is_cancelled()) {
      summary.cancelled = true;
      summary.warnings.push_back("批处理已取消；已完成的书籍保留其结果。");
      break;
    }

    BookResult book_result;
    book_result.book_directory = book;
    book_result.book_name = adapters::win32::file_name(book);

    // The artifact currently flowing into the next step.  Its paths are the ONLY input a
    // step may use -- never a directory scan.
    ArtifactType flowing_type = ArtifactType::kImageSet;
    std::vector<std::string> flowing_paths = images_in(original_dir(book));
    std::vector<core::PageOptions> split_options;
    bool dependency_failed = false;
    std::string blocked_reason;
    std::vector<OrganizeItem> completed_outputs;

    if (flowing_paths.empty()) {
      book_result.succeeded = false;
      book_result.failure_reason = "「原文件」中没有图片。";
      summary.failed_books += 1;
      // Every step is recorded as blocked so the report is explicit rather than blank.
      for (const PipelineStep& step : steps) {
        StepResult blocked;
        blocked.operation = step.operation;
        blocked.blocked = true;
        blocked.error = book_result.failure_reason;
        book_result.steps.push_back(std::move(blocked));
        completed += 1;
        if (progress) {
          progress("batch", completed, total_steps);
        }
      }
      summary.books.push_back(std::move(book_result));
      continue;
    }

    for (std::size_t index = 0; index < steps.size(); ++index) {
      if (cancel.is_cancelled()) {
        summary.cancelled = true;
        dependency_failed = true;
        blocked_reason = "批处理已取消。";
      }

      const PipelineStep& step = steps[index];
      const StepContract& contract = step_contract(step.operation);
      StepResult result;
      result.operation = step.operation;
      result.type = pipeline_output_type(step.operation, options.collage.print_order);

      if (dependency_failed) {
        // Dependency blocking: the docs require the failure to propagate rather than the
        // step consuming a stale directory.
        result.blocked = true;
        result.error = blocked_reason;
        book_result.steps.push_back(std::move(result));
        completed += 1;
        if (progress) {
          progress("batch", completed, total_steps);
        }
        continue;
      }

      // Output directory for this step, named by its ordinal as the legacy layout did.
      const std::string step_output = step_output_folder(book, index);

      const auto backup = contract.terminal ? core::Result<std::string>(std::string())
                                            : preserve_step_directory(step_output, "backup");
      if (!backup.ok()) {
        result.error = backup.error().message;
      } else switch (step.operation) {
        case BatchOperation::kSplit: {
          const auto items = probe_batch_split(flowing_paths, options);
          if (!items.ok()) {
            result.error = items.error().message;
            break;
          }
          SplitExportRequest request;
          request.utf8_output_dir = step_output;
          request.direction = split_direction(options);
          request.batch_compatible = legacy_batch(options);
          request.items = *items;
          auto predicted = predict_split_images(request.items, step_output, request.direction);
          if (!predicted.ok()) {
            result.error = predicted.error().message;
            break;
          }

          const auto exported = export_split(request, {}, cancel);
          if (!exported.ok()) {
            result.error = exported.error().message;
            if (exported.error().code == core::ErrorCode::kCancelled) {
              result.blocked = true;
            }
            break;
          }
          result.paths = exported->produced_names;
          for (std::size_t i = 0; i < result.paths.size(); ++i) {
            result.paths[i] = join_path(step_output, result.paths[i]);
          }
          result.artifact_set_id = "split";
          flowing_type = ArtifactType::kImageSet;
          flowing_paths = result.paths;
          if (flowing_paths != predicted->paths) {
            result.error = "分割导出的页序与批量试排不一致。";
            break;
          }
          split_options = std::move(predicted->split_options);
          break;
        }
        case BatchOperation::kComic: {
          CollageExportRequest request;
          request.asset_paths = flowing_paths;
          request.utf8_output_dir = step_output;
          request.recipe = options.collage;
          auto print_options = batch_print_options(options, std::move(split_options));
          request.batch_compatible = print_options.batch_compatible;
          request.page_options = std::move(print_options.page_options);
          split_options.clear();
          const auto exported = export_collage(request, {}, cancel);
          if (!exported.ok()) {
            result.error = exported.error().message;
            break;
          }
          result.paths.clear();
          for (const std::string& name : exported->summary.produced_names) {
            // serial_number.json is not an image; keep only images in the flowing set.
            if (name.size() > 4 && name.substr(name.size() - 4) == ".png") {
              result.paths.push_back(join_path(step_output, name));
            }
          }
          result.warnings = exported->summary.warnings;
          result.artifact_set_id = "comic";
          // A single-page-print collage produces a组/b组 subgroups, which is a different
          // artifact type and must be declared as such.
          const bool grouped = options.collage.print_order == core::PrintOrder::kSinglePage;
          if (grouped) {
            result.type = ArtifactType::kGroupedImageSet;
            flowing_type = ArtifactType::kGroupedImageSet;
          } else {
            flowing_type = ArtifactType::kImageSet;
          }
          flowing_paths = result.paths;
          break;
        }
        case BatchOperation::kPdf: {
          result.paths.clear();
          // Grouped input produces one PDF per group, exactly as the legacy batch did.
          if (flowing_type == ArtifactType::kGroupedImageSet) {
            bool created_any = false;
            for (const std::string group_name : {"a组", "b组"}) {
              std::vector<std::string> group_images;
              for (const std::string& path : flowing_paths) {
                if (adapters::win32::file_name(adapters::win32::parent_path(path)) == group_name) {
                  group_images.push_back(path);
                }
              }
              if (group_images.empty()) {
                result.warnings.push_back(group_name + " 中没有图片，已跳过。");
                continue;
              }
              ImagesToPdfRequest request;
              request.image_paths = group_images;
              request.utf8_output_file = join_path(step_output, group_name + ".pdf");
              request.merge_into_target = true;
              const auto exported = export_images_to_pdf(request, {}, cancel);
              if (!exported.ok()) {
                result.error = exported.error().message;
                break;
              }
              result.paths.push_back(request.utf8_output_file);
              created_any = true;
            }
            if (!result.error.empty()) {
              break;
            }
            if (!created_any) {
              result.error = "两个分组都没有可生成 PDF 的图片。";
              break;
            }
          } else {
            ImagesToPdfRequest request;
            request.image_paths = flowing_paths;
            request.utf8_output_file = join_path(step_output, "合并文档.pdf");
            const auto exported = export_images_to_pdf(request, {}, cancel);
            if (!exported.ok()) {
              result.error = exported.error().message;
              break;
            }
            result.paths.push_back(request.utf8_output_file);
          }
          result.artifact_set_id = "pdf";
          split_options.clear();
          flowing_type = ArtifactType::kPdfSet;
          flowing_paths = result.paths;
          break;
        }
        case BatchOperation::kPdfToImg: {
          const std::vector<std::string> pdfs =
              flowing_type == ArtifactType::kPdfSet ? flowing_paths : pdfs_in(original_dir(book));
          if (pdfs.empty()) {
            result.error = "没有可导出的 PDF 文件。";
            break;
          }
          result.paths.clear();
          for (const std::string& pdf : pdfs) {
            PdfToImagesRequest request;
            request.utf8_pdf_path = pdf;
            request.utf8_output_dir = step_output;
            request.dpi = options.pdf_export_dpi;
            // Batch naming prefixes the PDF stem, per the legacy batch behaviour.
            request.stem_prefixed = true;
            request.merge_into_target = true;
            const auto exported = export_pdf_to_images(request, {}, cancel);
            if (!exported.ok()) {
              result.error = exported.error().message;
              result.warnings.push_back("导出 " + adapters::win32::file_name(pdf) + " 失败。");
              // The legacy pipeline continued with the next PDF; keep that isolation.
              continue;
            }
            for (const std::string& name : exported->produced_names) {
              result.paths.push_back(join_path(step_output, name));
            }
          }
          result.artifact_set_id = "pdf_to_img";
          flowing_type = ArtifactType::kImageSet;
          flowing_paths = result.paths;
          break;
        }
        case BatchOperation::kFinal: {
          // Finalize only artifacts produced by this run. An explicit legacy
          // final-only pipeline still supports organizing stored step folders.
          result.paths.clear();
          auto items = completed_outputs;
          if (items.empty() && legacy_batch(options)) {
            const auto entries = adapters::win32::list_directory_entries(book);
            if (!entries.ok()) {
              result.error = entries.error().message;
              break;
            }
            for (const std::string& name : *entries) {
              if (name.size() == 2 && std::isdigit(static_cast<unsigned char>(name[0])) &&
                  std::isdigit(static_cast<unsigned char>(name[1]))) {
                const std::string path = join_path(book, name);
                if (adapters::win32::is_directory(path)) {
                  items.push_back({path, OrganizeAction::kIsolate});
                }
              }
            }
          }
          if (items.empty()) {
            result.error = "本次运行没有可整理的步骤产物。";
            break;
          }
          OrganizeRequest request;
          request.items = std::move(items);
          request.utf8_target_dir = join_path(book, "整理结果");
          request.utf8_quarantine_dir = join_path(book, "隔离项");
          request.backup_existing = true;
          const auto organized = execute_organize(request, {}, cancel);
          if (!organized.ok()) {
            result.error = organized.error().message;
            break;
          }
          result.warnings = organized->warnings;
          for (const OrganizeOperation& operation : organized->operations) {
            if (operation.performed) {
              result.paths.push_back(operation.destination);
            }
          }
          if (organized->cancelled || static_cast<std::size_t>(organized->done) != request.items.size()) {
            result.error = organized->cancelled ? "已取消最终整理。" : "部分步骤产物未能完成整理。";
          }
          result.artifact_set_id = "final";
          result.type = ArtifactType::kOrganizedSet;
          break;
        }
      }

      if (!contract.terminal && backup.ok()) {
        if (result.error.empty() && !backup->empty()) {
          result.warnings.push_back("本次重跑前的输出保存在 " + *backup);
        } else if (!result.error.empty()) {
          const auto partial = preserve_step_directory(step_output, "failed");
          if (!partial.ok()) {
            result.warnings.push_back("无法归档本次未完成结果：" + partial.error().message);
          } else if (!partial->empty()) {
            result.warnings.push_back("本次未完成结果保存在 " + *partial);
          }
          if (!backup->empty()) {
            if (!partial.ok() || !adapters::win32::rename_path(*backup, step_output).ok()) {
              result.warnings.push_back("此前的输出仍保存在 " + *backup);
            }
          }
        }
      }

      result.succeeded = result.error.empty();
      if (result.succeeded && !contract.terminal) {
        completed_outputs.push_back({step_output, step.keep_output ? OrganizeAction::kKeep
                                                                    : OrganizeAction::kIsolate});
      }
      if (!result.succeeded) {
        summary.cancelled = summary.cancelled || cancel.is_cancelled();
        dependency_failed = true;
        blocked_reason = std::string("上一步「") + batch_operation_label(step.operation) +
                         "」失败：" + result.error;
      }
      book_result.steps.push_back(std::move(result));
      completed += 1;
      if (progress) {
        progress("batch", completed, total_steps);
      }
    }

    book_result.succeeded = !dependency_failed;
    if (!book_result.succeeded && book_result.failure_reason.empty()) {
      book_result.failure_reason = blocked_reason;
    }
    if (book_result.succeeded) {
      summary.succeeded_books += 1;
    } else {
      summary.failed_books += 1;
    }
    summary.books.push_back(std::move(book_result));
  }

  return summary;
}

}  // namespace ccs::app

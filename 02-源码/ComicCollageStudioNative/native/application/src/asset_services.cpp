#include "ccs/app/asset_services.h"

#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ccs/adapters/win32_path.h"

namespace ccs::app {
namespace {

// Format an export index with the legacy `index:0{digits}d` rule.
std::string number_with_digits(std::int32_t index, std::int32_t digits) {
  const std::int32_t width = std::max<std::int32_t>(1, digits);
  std::string value = std::to_string(index);
  if (static_cast<std::int32_t>(value.size()) < width) {
    value.insert(0, static_cast<std::size_t>(width) - value.size(), '0');
  }
  return value;
}

}  // namespace

core::Result<ScanOutcome> scan_folder(const ScanRequest& request) {
  if (request.utf8_folder.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "未指定图片文件夹。");
  }
  if (!adapters::win32::is_directory(request.utf8_folder)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "选择的图片文件夹不存在。",
                             request.utf8_folder);
  }

  const auto names = adapters::win32::list_directory_entries(request.utf8_folder);
  if (!names.ok()) {
    return names.error();
  }

  ScanOutcome outcome;
  std::vector<core::ScannedFile> files;
  files.reserve(names->size());

  std::uint32_t sequence = 0;
  for (const std::string& name : *names) {
    const std::string full = adapters::win32::join_path(request.utf8_folder, name);
    if (!adapters::win32::is_file(full)) {
      continue;
    }
    if (!core::scan_accepts_name(request.policy, name)) {
      continue;
    }
    const auto stat = adapters::win32::stat_path(full);
    if (!stat.ok()) {
      outcome.skipped.push_back(name + ": 无法读取文件信息");
      continue;
    }
    core::ScannedFile file;
    file.relative_name = name;
    file.full_path = full;
    file.size_bytes = stat->size_bytes;
    file.modified_ticks = stat->modified_ticks;
    file.created_ticks = stat->created_ticks;
    file.sequence = sequence++;
    files.push_back(std::move(file));
  }

  if (files.empty()) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "该文件夹中没有可用的图片文件。",
                             request.utf8_folder);
  }

  files = core::sort_scanned_files(request.policy, std::move(files));

  outcome.assets.reserve(files.size());
  for (const core::ScannedFile& file : files) {
    ScannedAsset asset;
    asset.full_path = file.full_path;
    asset.display_name = file.relative_name;
    asset.size_bytes = file.size_bytes;
    asset.modified_ticks = file.modified_ticks;
    asset.created_ticks = file.created_ticks;

    if (request.probe_dimensions && request.probe != nullptr) {
      const auto dimensions = request.probe(request.probe_context, file.full_path);
      if (dimensions.ok()) {
        asset.width = dimensions->first;
        asset.height = dimensions->second;
        asset.is_landscape = asset.width > asset.height;
      } else {
        // A file that cannot be decoded is reported, not silently dropped: the user needs
        // to know why an image is missing from the run.
        outcome.skipped.push_back(file.relative_name + ": " + dimensions.error().message);
        continue;
      }
    }
    outcome.assets.push_back(std::move(asset));
  }

  if (outcome.assets.empty()) {
    return core::Error::make(core::ErrorCode::kUnsupportedFormat,
                             "扫描到的图片全部无法读取。", request.utf8_folder);
  }
  return outcome;
}

core::Result<SortExportPlan> plan_sort_export(const std::vector<std::string>& ordered_sources,
                                             std::int32_t digits,
                                             std::int32_t start_number) {
  if (ordered_sources.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可导出的图片。");
  }
  if (start_number < 0) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "起始编号不能为负数。");
  }

  SortExportPlan plan;
  plan.ordered_sources = ordered_sources;
  plan.output_names.reserve(ordered_sources.size());

  // Numbering starts at start_number and increments per source, preserving the extension
  // of each source (the legacy program kept `Path(source).suffix.lower()`).
  std::int32_t number = start_number;
  std::map<std::string, std::int32_t> seen;
  for (const std::string& source : ordered_sources) {
    const std::string name =
        number_with_digits(number, digits) + adapters::win32::file_extension(source);
    plan.output_names.push_back(name);
    const auto found = seen.find(name);
    if (found != seen.end()) {
      // Two sources would produce the same output name; report rather than overwrite.
      plan.conflicts.push_back(name);
    } else {
      seen[name] = number;
    }
    ++number;
  }
  return plan;
}

std::string selection_output_name(const std::string& display_name, bool selected) {
  if (!selected) {
    return display_name;
  }
  // Legacy: stem + "_00" + suffix.
  const std::string stem = adapters::win32::file_stem(display_name);
  const std::string extension = adapters::win32::file_extension(display_name);
  return stem + "_00" + extension;
}

core::Result<SelectionExportPlan> plan_selection_export(const std::vector<SelectionItem>& items) {
  if (items.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可导出的图片。");
  }
  SelectionExportPlan plan;
  std::map<std::string, std::int32_t> seen;

  for (const SelectionItem& item : items) {
    // Landscape images are copied but can never be selected: the legacy UI created no
    // clickable entry for them, and the copy keeps the original name.
    const bool effective_selected = item.selected && !item.is_landscape;
    const std::string output = selection_output_name(item.display_name, effective_selected);

    // A very real collision: an existing "a_00.png" alongside a selected "a.png".
    if (seen.find(output) != seen.end()) {
      plan.conflicts.push_back(output);
    } else {
      seen[output] = 1;
    }
    plan.copies.emplace_back(item.full_path, output);
    if (effective_selected) {
      ++plan.selected_count;
    }
    if (item.is_landscape) {
      ++plan.landscape_count;
    }
  }
  return plan;
}

core::Result<std::vector<SplitDecision>> plan_split(const std::vector<SplitItem>& items,
                                                   SplitDirection direction) {
  if (items.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "没有可分割的图片。");
  }

  std::vector<SplitDecision> decisions;
  decisions.reserve(items.size());
  std::map<std::string, std::int32_t> seen;

  auto record_name = [&](std::string name) {
    for (char& c : name) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return seen.emplace(std::move(name), 1).second;
  };

  for (const SplitItem& item : items) {
    const std::string stem = adapters::win32::file_stem(adapters::win32::file_name(item.source_path));
    const std::string extension =
        adapters::win32::file_extension(adapters::win32::file_name(item.source_path));

    SplitDecision decision;
    decision.source_path = item.source_path;

    // Legacy: split only when width > height.  A square image is NOT landscape and is
    // copied whole -- the docs call this out explicitly.
    if (item.width <= 0 || item.height <= 0) {
      return core::Error::make(core::ErrorCode::kUnsupportedFormat,
                               "图片尺寸无效，无法分割。", item.source_path);
    }
    if (item.width <= item.height) {
      decision.split = false;
      decision.copy_output_name = stem + extension;
      if (!record_name(decision.copy_output_name)) {
        return core::Error::make(core::ErrorCode::kOutputConflict,
                                 "分割输出名称重复。", decision.copy_output_name);
      }
      decisions.push_back(std::move(decision));
      continue;
    }

    // mid = width // 2 (integer floor).  For an odd width the right half is one pixel
    // wider, which is the legacy behaviour and matters for pixel-exact comparisons.
    const std::int32_t mid = item.width / 2;
    if (mid <= 0 || mid >= item.width) {
      return core::Error::make(core::ErrorCode::kUnsupportedFormat,
                               "图片宽度过小，无法分割。", item.source_path);
    }
    decision.split = true;
    decision.mid_x = mid;
    std::string split_extension = extension;
    for (char& c : split_extension) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (split_extension != ".jpg" && split_extension != ".jpeg") split_extension = ".png";

    // Direction decides which half is _01.
    if (direction == SplitDirection::kJapanese) {
      decision.left_output_name = stem + "_01" + split_extension;
      decision.right_output_name = stem + "_02" + split_extension;
    } else {
      decision.right_output_name = stem + "_01" + split_extension;
      decision.left_output_name = stem + "_02" + split_extension;
    }
    if (!record_name(decision.left_output_name) || !record_name(decision.right_output_name)) {
      return core::Error::make(core::ErrorCode::kOutputConflict,
                               "分割输出名称重复。", item.source_path);
    }
    decisions.push_back(std::move(decision));
  }
  return decisions;
}

}  // namespace ccs::app

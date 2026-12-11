#include "ccs/app/print_plan.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_set>

#include "ccs/core/layout.h"
#include "ccs/core/paper.h"

namespace ccs::app {
namespace {

using Json = nlohmann::json;

Json nullable_number(std::int32_t value) {
  return value > 0 ? Json(value) : Json(nullptr);
}

Json nullable_name(const char* value) {
  return *value != '\0' ? Json(value) : Json(nullptr);
}

core::PageFit effective_fit(const core::LogicalPage& page, const core::CollageRecipe& recipe) {
  if (recipe.imposition_version == core::ImpositionVersion::kCorrected) {
    return page.options.fit.value_or(core::PageFit::kFill);
  }
  const auto slash = page.asset_id.find_last_of("/\\");
  return page.asset_id.find('_', slash == std::string::npos ? 0 : slash + 1) != std::string::npos
             ? core::PageFit::kGutter : core::PageFit::kFill;
}

Json page_json(const core::LogicalPage& page, const core::CollageRecipe& recipe) {
  const core::PageFit fit = effective_fit(page, recipe);
  const bool legacy_free_region = recipe.imposition_version == core::ImpositionVersion::kLegacy &&
                                  fit == core::PageFit::kGutter;
  return Json{{"assetPath", page.asset_id}, {"blank", page.is_blank()},
              {"pageNumber", nullable_number(page.page_number)},
              {"sourceIndex", nullable_number(page.options.source_index)},
              {"blankReason", nullable_name(core::blank_reason_name(page.blank_reason))},
              {"fit", core::page_fit_name(fit)},
              {"fitRegion", legacy_free_region ? "half_sheet" : "tile"},
              {"chapterStart", page.options.chapter_start},
              {"splitPart", nullable_name(core::split_part_name(page.options.split_part))}};
}

Json audit_json(const core::ImpositionResult& plan, std::size_t source_count) {
  std::size_t blank_count = 0;
  for (std::size_t canvas_index = 0; canvas_index < plan.canvases.size(); ++canvas_index) {
    const core::CanvasEntry& canvas = plan.canvases[canvas_index];
    for (std::size_t slot = 0; slot < canvas.pages.size(); ++slot) {
      const core::LogicalPage& page = canvas.pages[slot];
      if (page.is_blank()) {
        ++blank_count;
      }
    }
  }
  return Json{{"ok", plan.missing_sources.empty() && plan.duplicate_sources.empty()},
              {"sourceCount", source_count},
              {"duplicateSources", plan.duplicate_sources},
              {"missingSources", plan.missing_sources},
              {"blankCount", blank_count}};
}

Json print_instructions(const core::CollageRecipe& recipe) {
  Json out{{"duplexFlip", nullptr}, {"cut", nullptr}, {"fold", nullptr},
           {"steps", Json::array()}};
  Json& steps = out["steps"];
  if (recipe.imposition_version == core::ImpositionVersion::kLegacy) {
    steps.push_back("旧版兼容采用旧页序。请逐面核对页码、补白和打印机翻面方向。");
    return out;
  }
  const bool landscape = recipe.orientation == core::Orientation::kLandscape;
  const bool saddle = recipe.base_mode == core::BaseMode::kSaddleStitch;
  const bool cut_stack = !landscape && recipe.base_mode == core::BaseMode::kVerticalSingle;
  const bool duplex = saddle || cut_stack || recipe.print_order != core::PrintOrder::kNormal;
  steps.push_back("选择计划纸张、实际大小（100%），关闭驱动的自动旋转与多页合一。");
  if (recipe.dpi != 300) {
    steps.push_back("当前 PNG 的 DPI 仅写入元数据。若打印程序按图像元数据定实际大小，请使用 300 DPI 导出。");
  }
  if (duplex) {
    out["duplexFlip"] = landscape ? "short_edge" : "long_edge";
    steps.push_back(landscape ? "横纸按短边翻转，正反面页首朝同一条纸边。"
                              : "竖纸按长边翻转，正反面页首朝同一条纸边。");
    if (recipe.print_order == core::PrintOrder::kSinglePage) {
      steps.push_back("手动双面时，a组为正面，b组为逆纸张号排列的反面。先用一张试纸确认进纸方向。");
    }
  }
  if (saddle) {
    out["fold"] = "vertical_center";
    if (!landscape) {
      out["cut"] = "horizontal_center";
      steps.push_back("双面印好后，从纸面横向中线裁开，得到上、下两条双页。");
    }
    steps.push_back("每条双页沿竖向中线对折。每帖按纸张号由外到内套叠，竖版同一纸张的上条在下条外。");
    steps.push_back(recipe.reading_mode == core::ReadingMode::kJapanese ?
        "右侧书脊，按日漫方向翻验页码。" : "左侧书脊，按国漫方向翻验页码。");
  } else if (cut_stack) {
    out["cut"] = "quadrants";
    steps.push_back("按横向、竖向中线裁成四叠。每叠保持纸张号升序。");
    steps.push_back(recipe.reading_mode == core::ReadingMode::kJapanese ?
        "按右上、左上、右下、左下顺序合叠，右侧装订。" :
        "按左上、右上、左下、右下顺序合叠，左侧装订。");
  }
  return out;
}

}  // namespace

core::Result<std::vector<core::PageOptions>> parse_page_options(const Json& value) {
  auto invalid = [](const char* message) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, message);
  };
  if (!value.is_array()) {
    return invalid("pageOptions 必须是逐页标记数组。");
  }
  std::vector<core::PageOptions> result;
  std::unordered_set<std::int32_t> indices;
  for (const Json& entry : value) {
    if (!entry.is_object() || !entry.contains("sourceIndex") ||
        !entry["sourceIndex"].is_number_integer()) {
      return invalid("逐页标记必须包含 1 基 sourceIndex。");
    }
    const auto& raw_index = entry["sourceIndex"];
    if (raw_index < 1 || raw_index > std::numeric_limits<std::int32_t>::max()) {
      return invalid("sourceIndex 超出支持范围。");
    }
    core::PageOptions option;
    option.source_index = raw_index.get<std::int32_t>();
    if (!indices.insert(option.source_index).second) {
      return invalid("同一原稿实例有重复的逐页标记。");
    }
    if (entry.contains("chapterStart")) {
      if (!entry["chapterStart"].is_boolean()) {
        return invalid("chapterStart 必须为布尔值。");
      }
      option.chapter_start = entry["chapterStart"].get<bool>();
    }
    if (entry.contains("splitPart")) {
      const auto& part = entry["splitPart"];
      if (part == "left") {
        option.split_part = core::SplitPart::kLeft;
      } else if (part == "right") {
        option.split_part = core::SplitPart::kRight;
      } else if (!part.is_null()) {
        return invalid("splitPart 必须为 left 或 right。");
      }
    }
    if (entry.contains("fit")) {
      const auto& fit = entry["fit"];
      if (fit == "fill") {
        option.fit = core::PageFit::kFill;
      } else if (fit == "contain") {
        option.fit = core::PageFit::kContain;
      } else if (fit == "gutter") {
        option.fit = core::PageFit::kGutter;
      } else if (!fit.is_null()) {
        return invalid("fit 必须为 fill、contain 或 gutter。");
      }
    }
    result.push_back(option);
  }
  return result;
}

Json page_options_json(const std::vector<core::PageOptions>& options) {
  Json result = Json::array();
  for (const core::PageOptions& option : options) {
    Json row{{"sourceIndex", option.source_index}};
    if (option.chapter_start) {
      row["chapterStart"] = true;
    }
    if (option.split_part != core::SplitPart::kNone) {
      row["splitPart"] = core::split_part_name(option.split_part);
    }
    if (option.fit.has_value()) {
      row["fit"] = core::page_fit_name(*option.fit);
    }
    result.push_back(std::move(row));
  }
  return result;
}

Json print_plan_json(const core::ImpositionResult& plan, const core::CollageRecipe& recipe,
                     std::size_t source_count) {
  Json canvases = Json::array();
  std::vector<Json> locations(plan.reading_pages.size(), Json::array());
  for (std::size_t i = 0; i < plan.canvases.size(); ++i) {
    const core::CanvasEntry& canvas = plan.canvases[i];
    Json pages = Json::array();
    for (std::size_t j = 0; j < canvas.pages.size(); ++j) {
      const core::LogicalPage& page = canvas.pages[j];
      const auto slot = core::visual_slot(static_cast<std::int32_t>(j), recipe.reading_mode);
      Json entry = page_json(page, recipe);
      entry["visualSlot"] = slot;
      const auto number = static_cast<std::size_t>(page.page_number);
      if (number > 0 && number <= locations.size()) {
        locations[number - 1].push_back(Json{{"canvasIndex", i}, {"visualSlot", slot}});
      }
      pages.push_back(std::move(entry));
    }
    canvases.push_back(Json{{"index", i}, {"fileName", core::export_file_name(recipe, i)},
                           {"groupDir", core::print_group_dir(recipe, canvas, i)},
                           {"signatureNumber", nullable_number(canvas.signature_number)},
                           {"sheetNumber", nullable_number(canvas.sheet_number)},
                           {"sheetInSignature", nullable_number(canvas.sheet_in_signature)},
                           {"side", nullable_name(core::sheet_side_name(canvas.side))},
                           {"pages", std::move(pages)}});
  }

  Json reading = Json::array();
  for (std::size_t i = 0; i < plan.reading_pages.size(); ++i) {
    Json page = page_json(plan.reading_pages[i], recipe);
    page["locations"] = std::move(locations[i]);
    reading.push_back(std::move(page));
  }

  Json warnings = Json::array();
  for (const core::PlanWarning& warning : plan.warnings) {
    warnings.push_back(Json{{"code", warning.code}, {"message", warning.message},
                            {"context", warning.context}});
  }
  const bool landscape = recipe.orientation == core::Orientation::kLandscape;
  const auto pixels = core::imposition_canvas_px(recipe);
  const core::PaperDefinition* paper = core::find_paper(recipe.paper);
  return Json{{"impositionVersion", core::imposition_version_name(recipe.imposition_version)},
              {"effectiveBaseMode", plan.fell_back_to_natural ? "natural" :
                                    core::base_mode_name(recipe.base_mode)},
              {"canvasCount", plan.canvases.size()}, {"logicalPageCount", plan.logical_page_count},
              {"sheetCount", nullable_number(plan.sheet_count)},
              {"signatureCount", nullable_number(plan.signature_count)},
              {"canvasWidthPx", pixels.width}, {"canvasHeightPx", pixels.height},
              {"paperWidthMm", paper ? (landscape ? paper->mm.height_mm : paper->mm.width_mm) : 0},
              {"paperHeightMm", paper ? (landscape ? paper->mm.width_mm : paper->mm.height_mm) : 0},
              {"canvases", std::move(canvases)}, {"readingPages", std::move(reading)},
              {"audit", audit_json(plan, source_count)},
              {"printInstructions", print_instructions(recipe)},
              {"warnings", std::move(warnings)}};
}

Json compare_print_versions(const std::vector<std::string>& asset_ids,
                            const core::ImpositionResult& current,
                            const core::CollageRecipe& recipe,
                            const core::ImpositionOptions& options) {
  core::CollageRecipe other_recipe = recipe;
  other_recipe.imposition_version = recipe.imposition_version == core::ImpositionVersion::kLegacy
      ? core::ImpositionVersion::kCorrected : core::ImpositionVersion::kLegacy;
  Json out{{"fromVersion", core::imposition_version_name(recipe.imposition_version)},
           {"toVersion", core::imposition_version_name(other_recipe.imposition_version)},
           {"changedCanvasCount", 0}, {"changedCanvasIndices", Json::array()},
           {"changes", Json::array()}, {"alternateCanvasCount", nullptr},
           {"notes", Json::array({"修正版按物理纸张区分正反面，竖四拼提供裁折步骤。",
                                  "修正版用逐页标记设置章起、分割与适配。章首占偶数页，独立于帖尾补白；旧版按文件名判断。",
                                  "两种排页均按固定 300 DPI 生成画布像素，所选 DPI 只写到 PNG 元数据。"})}};
  const auto other = core::build_imposition(asset_ids, other_recipe, options);
  if (!other.ok()) {
    out["alternateError"] = Json{{"code", core::error_code_name(other.error().code)},
        {"message", other.error().message}, {"details", other.error().details}};
    return out;
  }
  out["alternateCanvasCount"] = other->canvases.size();
  out["alternateAudit"] = audit_json(*other, asset_ids.size());
  Json& changed = out["changedCanvasIndices"];
  Json& changes = out["changes"];
  const auto count = std::max(current.canvases.size(), other->canvases.size());
  const auto side_name = [](const core::CanvasEntry* canvas) {
    return canvas ? nullable_name(core::sheet_side_name(canvas->side)) : Json(nullptr);
  };
  const auto slot_json = [](const core::CanvasEntry* canvas, const core::CollageRecipe& recipe,
                            std::size_t logical_slot, std::int32_t visual) {
    if (canvas == nullptr || logical_slot >= canvas->pages.size()) {
      return Json(nullptr);
    }
    Json page = page_json(canvas->pages[logical_slot], recipe);
    page["visualSlot"] = visual;
    return page;
  };
  for (std::size_t i = 0; i < count; ++i) {
    const core::CanvasEntry* before = i < current.canvases.size() ? &current.canvases[i] : nullptr;
    const core::CanvasEntry* after = i < other->canvases.size() ? &other->canvases[i] : nullptr;
    const bool face_changed = before == nullptr || after == nullptr ||
        before->side != after->side || before->sheet_number != after->sheet_number ||
        before->signature_number != after->signature_number ||
        core::print_group_dir(recipe, *before, i) != core::print_group_dir(other_recipe, *after, i);
    const auto first_change = changes.size();
    const auto slots = core::pages_per_canvas(recipe.orientation);
    for (std::int32_t visual = 0; visual < slots; ++visual) {
      const auto logical_slot = static_cast<std::size_t>(core::visual_slot(visual, recipe.reading_mode));
      Json from = slot_json(before, recipe, logical_slot, visual);
      Json to = slot_json(after, other_recipe, logical_slot, visual);
      if (face_changed || from != to) {
        changes.push_back(Json{{"canvasIndex", i}, {"visualSlot", visual},
                               {"from", std::move(from)}, {"to", std::move(to)},
                               {"fromSide", side_name(before)}, {"toSide", side_name(after)}});
      }
    }
    if (changes.size() != first_change) {
      changed.push_back(i);
    }
  }
  out["changedCanvasCount"] = changed.size();
  return out;
}

}  // namespace ccs::app

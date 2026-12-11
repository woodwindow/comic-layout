#include "ccs/core/recipe.h"

#include <algorithm>
#include <array>

namespace ccs::core {
namespace {

constexpr std::int32_t kLegacyCanvasBaseWidth = 3508;

}  // namespace

const char* orientation_name(Orientation value) noexcept {
  return value == Orientation::kLandscape ? "landscape" : "portrait";
}

const char* reading_mode_name(ReadingMode value) noexcept {
  return value == ReadingMode::kJapanese ? "japanese" : "chinese";
}

const char* imposition_version_name(ImpositionVersion value) noexcept {
  return value == ImpositionVersion::kCorrected ? "corrected" : "legacy";
}

bool parse_imposition_version(const std::string& text, ImpositionVersion& out) noexcept {
  if (text == "legacy") {
    out = ImpositionVersion::kLegacy;
    return true;
  }
  if (text == "corrected") {
    out = ImpositionVersion::kCorrected;
    return true;
  }
  return false;
}

const char* page_fit_name(PageFit value) noexcept {
  switch (value) {
    case PageFit::kContain: return "contain";
    case PageFit::kGutter: return "gutter";
    case PageFit::kFill: return "fill";
  }
  return "fill";
}

const char* split_part_name(SplitPart value) noexcept {
  switch (value) {
    case SplitPart::kLeft: return "left";
    case SplitPart::kRight: return "right";
    case SplitPart::kNone: return "";
  }
  return "";
}

const char* base_mode_name(BaseMode value) noexcept {
  switch (value) {
    case BaseMode::kNatural:
      return "natural";
    case BaseMode::kSaddleStitch:
      return "saddle";
    case BaseMode::kVerticalSingle:
      return "vertical_single";
  }
  return "natural";
}

const char* base_mode_label(BaseMode value) noexcept {
  switch (value) {
    case BaseMode::kNatural:
      return "自然顺序";
    case BaseMode::kSaddleStitch:
      return "骑马钉";
    case BaseMode::kVerticalSingle:
      return "单页装订（竖版）";
  }
  return "自然顺序";
}

const char* print_order_name(PrintOrder value) noexcept {
  switch (value) {
    case PrintOrder::kNormal:
      return "normal";
    case PrintOrder::kDoublePage:
      return "double_page";
    case PrintOrder::kSinglePage:
      return "single_page";
  }
  return "normal";
}

const char* print_order_label(PrintOrder value) noexcept {
  switch (value) {
    case PrintOrder::kNormal:
      return "正常顺序";
    case PrintOrder::kDoublePage:
      return "双页打印";
    case PrintOrder::kSinglePage:
      return "单页打印";
  }
  return "正常顺序";
}

bool parse_orientation(const std::string& text, Orientation& out) noexcept {
  if (text == "landscape") {
    out = Orientation::kLandscape;
    return true;
  }
  if (text == "portrait") {
    out = Orientation::kPortrait;
    return true;
  }
  return false;
}

bool parse_reading_mode(const std::string& text, ReadingMode& out) noexcept {
  if (text == "japanese") {
    out = ReadingMode::kJapanese;
    return true;
  }
  if (text == "chinese") {
    out = ReadingMode::kChinese;
    return true;
  }
  return false;
}

bool parse_base_mode(const std::string& label, BaseMode& out) noexcept {
  if (label == "自然顺序") {
    out = BaseMode::kNatural;
    return true;
  }
  if (label == "骑马钉") {
    out = BaseMode::kSaddleStitch;
    return true;
  }
  if (label == "单页装订（竖版）" || label == "单页装订(竖版)") {
    out = BaseMode::kVerticalSingle;
    return true;
  }
  return false;
}

bool parse_print_order(const std::string& label, PrintOrder& out) noexcept {
  if (label == "正常顺序") {
    out = PrintOrder::kNormal;
    return true;
  }
  if (label == "双页打印") {
    out = PrintOrder::kDoublePage;
    return true;
  }
  if (label == "单页打印") {
    out = PrintOrder::kSinglePage;
    return true;
  }
  return false;
}

CollageRecipe normalise(const CollageRecipe& recipe) {
  CollageRecipe result = recipe;
  // CollageSettings.normalized() clamps exactly these and nothing about geometry.
  const std::int32_t minimum_sheets =
      result.imposition_version == ImpositionVersion::kCorrected ? 1 : 2;
  result.sheets_per_group = std::max(result.sheets_per_group, minimum_sheets);
  if (result.threads < 1) {
    result.threads = 1;
  }
  if (result.dpi <= 0) {
    result.dpi = 300;
  }
  if (result.name_digits < 1) {
    result.name_digits = 1;
  }
  return result;
}

Result<void> validate_recipe(const CollageRecipe& recipe) {
  if (recipe.spacing < 0) {
    return Error::make(ErrorCode::kInvalidArgument, "间距不能为负数。",
                       "spacing=" + std::to_string(recipe.spacing));
  }
  if (recipe.margin < 0) {
    return Error::make(ErrorCode::kInvalidArgument, "边距不能为负数。",
                       "margin=" + std::to_string(recipe.margin));
  }
  if (recipe.page_font_size < 0) {
    return Error::make(ErrorCode::kInvalidArgument, "页码字号不能为负数。",
                       "page_font_size=" + std::to_string(recipe.page_font_size));
  }
  const std::int32_t minimum_sheets =
      recipe.imposition_version == ImpositionVersion::kCorrected ? 1 : 2;
  if (recipe.sheets_per_group < minimum_sheets || recipe.sheets_per_group > 10000) {
    return Error::make(ErrorCode::kInvalidArgument, "每帖纸张数超出支持范围。",
                       "sheets_per_group=" + std::to_string(recipe.sheets_per_group));
  }
  // The legacy export always writes PNG; a non-PNG extension in a migrated config
  // is recorded as a difference rather than honoured.
  if (recipe.extension != ".png") {
    return Error::make(ErrorCode::kUnsupportedFormat,
                       "首版拼贴导出统一为 PNG。", "extension=" + recipe.extension);
  }
  if (recipe.dpi <= 0 || recipe.dpi > 2400) {
    return Error::make(ErrorCode::kInvalidArgument, "DPI 超出允许范围。",
                       "dpi=" + std::to_string(recipe.dpi));
  }
  if (recipe.name_digits < 1 || recipe.name_digits > 9) {
    return Error::make(ErrorCode::kInvalidArgument, "编号位数超出允许范围。",
                       "name_digits=" + std::to_string(recipe.name_digits));
  }
  if (recipe.start_num < 0) {
    return Error::make(ErrorCode::kInvalidArgument, "起始编号不能为负数。",
                       "start_num=" + std::to_string(recipe.start_num));
  }
  return make_ok();
}

CollageRecipe legacy_defaults(RecipeDefaults which) {
  CollageRecipe recipe;
  recipe.defaults_origin = which;
  switch (which) {
    case RecipeDefaults::kSettingsDataclass:
      // collage_engine.CollageSettings field defaults.
      recipe.orientation = Orientation::kLandscape;
      recipe.spacing = 60;
      recipe.margin = 80;
      recipe.page_offset_x = 0;
      recipe.page_offset_y = 0;
      recipe.base_mode = BaseMode::kNatural;
      recipe.print_order = PrintOrder::kNormal;
      recipe.sheets_per_group = 4;
      recipe.threads = 4;
      break;
    case RecipeDefaults::kUtilsDefaultConfig:
      // utils.DEFAULT_CONFIG.
      recipe.orientation = Orientation::kPortrait;
      recipe.spacing = 95;
      recipe.margin = 55;
      recipe.page_offset_x = 0;
      recipe.page_offset_y = 46;
      recipe.base_mode = BaseMode::kSaddleStitch;
      recipe.print_order = PrintOrder::kNormal;
      recipe.sheets_per_group = 4;
      recipe.threads = 8;
      recipe.show_guides = true;
      break;
    case RecipeDefaults::kShippedConfigJson:
      // config.json beside the legacy executable: identical to DEFAULT_CONFIG
      // except batch_task_list, which does not affect collage geometry.
      recipe = legacy_defaults(RecipeDefaults::kUtilsDefaultConfig);
      recipe.defaults_origin = which;
      break;
  }
  return recipe;
}

std::int32_t pages_per_canvas(Orientation orientation) noexcept {
  return orientation == Orientation::kLandscape ? 2 : 4;
}

std::int32_t group_size_pages(std::int32_t sheets_per_group) noexcept {
  return std::max<std::int32_t>(2, sheets_per_group) * 2;
}

}  // namespace ccs::core

#include "ccs/app/project_store.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/print_plan.h"
#include "ccs/core/paper.h"
#include "nlohmann/json.hpp"

namespace ccs::app {
namespace {

using Json = nlohmann::json;

core::Error invalid(const std::string& message, const std::string& details = {}) {
  return core::Error::make(core::ErrorCode::kInvalidArgument, message, details);
}

// Serialise the collage recipe.  Field names are camelCase to match the protocol.
Json recipe_to_json(const core::CollageRecipe& recipe) {
  Json json;
  json["paper"] = recipe.paper;
  json["orientation"] = core::orientation_name(recipe.orientation);
  json["readingDirection"] = core::reading_mode_name(recipe.reading_mode);
  json["baseMode"] = core::base_mode_label(recipe.base_mode);
  json["printOrder"] = core::print_order_label(recipe.print_order);
  json["impositionVersion"] = core::imposition_version_name(recipe.imposition_version);
  json["margin"] = recipe.margin;
  json["spacing"] = recipe.spacing;
  json["pageFontSize"] = recipe.page_font_size;
  json["pageOffsetX"] = recipe.page_offset_x;
  json["pageOffsetY"] = recipe.page_offset_y;
  json["dpi"] = recipe.dpi;
  json["sheetsPerGroup"] = recipe.sheets_per_group;
  json["nameDigits"] = recipe.name_digits;
  json["startNumber"] = recipe.start_num;
  json["fillBlank"] = recipe.fill_blank;
  json["showPageNumbers"] = recipe.show_page_num;
  json["showGuides"] = recipe.show_guides;
  json["extension"] = recipe.extension;
  json["fontPath"] = recipe.font_path;
  json["threads"] = recipe.threads;
  return json;
}

core::Result<core::CollageRecipe> recipe_from_json(const Json& json) {
  core::CollageRecipe recipe;
  if (!json.is_object()) {
    return invalid("项目中的拼贴配方不是对象。");
  }
  auto read_string = [&](const char* key, std::string& target) -> core::Error {
    if (!json.contains(key)) {
      return core::Error{};
    }
    if (!json[key].is_string()) {
      return invalid(std::string("字段类型错误：") + key);
    }
    target = json[key].get<std::string>();
    return core::Error{};
  };
  auto read_int = [&](const char* key, std::int32_t& target) -> core::Error {
    if (!json.contains(key)) {
      return core::Error{};
    }
    if (!json[key].is_number_integer()) {
      return invalid(std::string("字段类型错误：") + key);
    }
    target = json[key].get<std::int32_t>();
    return core::Error{};
  };
  auto read_bool = [&](const char* key, bool& target) -> core::Error {
    if (!json.contains(key)) {
      return core::Error{};
    }
    if (!json[key].is_boolean()) {
      return invalid(std::string("字段类型错误：") + key);
    }
    target = json[key].get<bool>();
    return core::Error{};
  };

  std::string text;
  if (const auto error = read_string("impositionVersion", text);
      error.code != core::ErrorCode::kNone) {
    return error;
  }
  if (json.contains("impositionVersion") &&
      !core::parse_imposition_version(text, recipe.imposition_version)) {
    return invalid("项目中的排页版本无效。", text);
  }
  text.clear();
  if (const auto error = read_string("paper", text); error.code != core::ErrorCode::kNone) {
    return error;
  }
  if (!text.empty()) {
    if (core::find_paper(text) == nullptr) {
      return invalid("项目中的纸张规格未知。", text);
    }
    recipe.paper = text;
  }

  text.clear();
  if (const auto error = read_string("orientation", text); error.code != core::ErrorCode::kNone) {
    return error;
  }
  if (!text.empty() && !core::parse_orientation(text, recipe.orientation)) {
    return invalid("项目中的方向值无效。", text);
  }

  text.clear();
  if (const auto error = read_string("readingDirection", text); error.code != core::ErrorCode::kNone) {
    return error;
  }
  if (!text.empty() && !core::parse_reading_mode(text, recipe.reading_mode)) {
    return invalid("项目中的阅读方向无效。", text);
  }

  text.clear();
  if (const auto error = read_string("baseMode", text); error.code != core::ErrorCode::kNone) {
    return error;
  }
  if (!text.empty() && !core::parse_base_mode(text, recipe.base_mode)) {
    return invalid("项目中的装订方式无效。", text);
  }

  text.clear();
  if (const auto error = read_string("printOrder", text); error.code != core::ErrorCode::kNone) {
    return error;
  }
  if (!text.empty() && !core::parse_print_order(text, recipe.print_order)) {
    return invalid("项目中的打印顺序无效。", text);
  }

  for (const auto& [key, target] :
       std::vector<std::pair<const char*, std::int32_t*>>{
           {"margin", &recipe.margin},
           {"spacing", &recipe.spacing},
           {"pageFontSize", &recipe.page_font_size},
           {"pageOffsetX", &recipe.page_offset_x},
           {"pageOffsetY", &recipe.page_offset_y},
           {"dpi", &recipe.dpi},
           {"sheetsPerGroup", &recipe.sheets_per_group},
           {"nameDigits", &recipe.name_digits},
           {"startNumber", &recipe.start_num},
           {"threads", &recipe.threads},
       }) {
    if (const auto error = read_int(key, *target); error.code != core::ErrorCode::kNone) {
      return error;
    }
  }
  for (const auto& [key, target] :
       std::vector<std::pair<const char*, bool*>>{
           {"fillBlank", &recipe.fill_blank},
           {"showPageNumbers", &recipe.show_page_num},
           {"showGuides", &recipe.show_guides},
       }) {
    if (const auto error = read_bool(key, *target); error.code != core::ErrorCode::kNone) {
      return error;
    }
  }
  if (json.contains("fontPath") && json["fontPath"].is_string()) {
    recipe.font_path = json["fontPath"].get<std::string>();
  }

  // Validate what the file claimed rather than trusting it.
  const auto validated = core::validate_recipe(recipe);
  if (!validated.ok()) {
    const core::Error& error = validated.error();
    return core::Error::make(
        error.code == core::ErrorCode::kNone ? core::ErrorCode::kInvalidArgument : error.code,
        error.message.empty() ? std::string("项目中的拼贴配方校验失败。") : error.message,
        error.details);
  }
  return core::normalise(recipe);
}

}  // namespace

core::Result<void> save_project(const std::string& utf8_path, const Project& project) {
  if (utf8_path.empty()) {
    return invalid("未指定项目文件路径。");
  }
  const std::string directory = adapters::win32::parent_path(utf8_path);
  if (!directory.empty()) {
    const auto created = adapters::win32::create_directories(directory);
    if (!created.ok()) {
      return created.error();
    }
  }

  Json json;
  json["schemaVersion"] = project.schema_version;
  json["projectId"] = project.project_id;
  json["title"] = project.title;
  json["activeWorkspace"] = project.active_workspace;

  Json assets = Json::array();
  for (const ProjectAssetRef& asset : project.assets) {
    Json entry;
    entry["assetId"] = asset.asset_id;
    // Persist the relative form: an absolute path would break when the folder is moved.
    if (asset.absolute) {
      entry["absolutePath"] = asset.relative_path;
    } else {
      entry["relativePath"] = asset.relative_path;
    }
    entry["displayName"] = asset.display_name;
    entry["width"] = asset.width;
    entry["height"] = asset.height;
    entry["sizeBytes"] = asset.size_bytes;
    entry["modifiedTicks"] = asset.modified_ticks;
    assets.push_back(std::move(entry));
  }
  json["assets"] = std::move(assets);
  json["orderedAssetIds"] = project.ordered_asset_ids;
  json["selectedAssetIds"] = project.selected_asset_ids;

  Json recipes;
  recipes["collage"] = recipe_to_json(project.recipes.collage);
  recipes["collage"]["pageOptions"] = page_options_json(project.recipes.collage_page_options);
  recipes["cover"] = Json{
      {"canvasPaper", project.recipes.cover_canvas_paper},
      {"bookPaper", project.recipes.cover_book_paper},
      {"bookLandscape", project.recipes.cover_book_landscape},
      {"showFlap", project.recipes.cover_show_flap},
      {"spineWidthMm", project.recipes.cover_spine_width_mm},
      {"dpi", project.recipes.cover_dpi},
      {"puzzleMode", project.recipes.cover_puzzle_mode},
      {"doubleExport", project.recipes.cover_double_export},
      {"cropMarks", project.recipes.cover_crop_marks},
      {"spineColor", project.recipes.cover_spine_color},
  };
  json["recipes"] = std::move(recipes);

  // Preserve unknown fields from a newer schema verbatim.
  if (!project.preserved_unknown_json.empty()) {
    const Json extra = Json::parse(project.preserved_unknown_json, nullptr, false);
    if (!extra.is_discarded() && extra.is_object()) {
      for (auto it = extra.begin(); it != extra.end(); ++it) {
        if (!json.contains(it.key())) {
          json[it.key()] = it.value();
        }
      }
    }
  }

  // Atomic write: temp file, flush, replace.  write_file_atomic already does exactly that,
  // so a crash leaves the previous valid project rather than a truncated one.
  const std::string text = json.dump(2, ' ', false, Json::error_handler_t::replace);
  const std::vector<std::uint8_t> bytes(text.begin(), text.end());
  return adapters::win32::write_file_atomic(utf8_path, bytes);
}

core::Result<ProjectLoadResult> load_project(const std::string& utf8_path) {
  const auto raw = adapters::win32::read_file(utf8_path);
  if (!raw.ok()) {
    return raw.error();
  }
  const std::string text(raw->begin(), raw->end());
  const Json json = Json::parse(text, nullptr, false);
  if (json.is_discarded() || !json.is_object()) {
    return invalid("项目文件不是合法的 JSON 对象。", utf8_path);
  }

  ProjectLoadResult result;
  Project& project = result.project;

  const std::string version =
      json.contains("schemaVersion") && json["schemaVersion"].is_string()
          ? json["schemaVersion"].get<std::string>()
          : std::string();
  if (version.empty()) {
    return invalid("项目文件缺少 schemaVersion。", utf8_path);
  }
  if (version != std::to_string(kProjectSchemaVersion)) {
    // Refuse rather than guess: silently misreading a newer file could change a book's
    // page order.
    return core::Error::make(core::ErrorCode::kUnsupportedProtocol,
                             "项目文件的版本不受支持：" + version + "（本程序支持 " +
                                 std::to_string(kProjectSchemaVersion) + "）。",
                             utf8_path);
  }
  project.schema_version = version;
  project.project_id = json.value("projectId", std::string());
  project.title = json.value("title", std::string());
  project.active_workspace = json.value("activeWorkspace", std::string("sort"));

  const std::string project_directory = adapters::win32::parent_path(utf8_path);

  if (json.contains("assets") && json["assets"].is_array()) {
    for (const Json& entry : json["assets"]) {
      if (!entry.is_object()) {
        continue;
      }
      ProjectAssetRef asset;
      asset.asset_id = entry.value("assetId", std::string());
      asset.display_name = entry.value("displayName", std::string());
      asset.width = entry.value("width", 0);
      asset.height = entry.value("height", 0);
      asset.size_bytes = entry.value("sizeBytes", std::uint64_t{0});
      asset.modified_ticks = entry.value("modifiedTicks", std::int64_t{0});

      std::string resolved;
      if (entry.contains("absolutePath") && entry["absolutePath"].is_string()) {
        asset.absolute = true;
        asset.relative_path = entry["absolutePath"].get<std::string>();
        resolved = asset.relative_path;
      } else if (entry.contains("relativePath") && entry["relativePath"].is_string()) {
        asset.relative_path = entry["relativePath"].get<std::string>();
        resolved = adapters::win32::join_path(project_directory, asset.relative_path);
      }

      // Resolve and classify.  A missing asset is MARKED, not dropped.
      if (resolved.empty() || !adapters::win32::is_file(resolved)) {
        asset.link_state = AssetLinkState::kMissing;
        ++result.missing_asset_count;
      } else {
        const auto stat = adapters::win32::stat_path(resolved);
        if (stat.ok() && (stat->size_bytes != asset.size_bytes ||
                          stat->modified_ticks != asset.modified_ticks)) {
          asset.link_state = AssetLinkState::kChanged;
          ++result.changed_asset_count;
        } else {
          asset.link_state = AssetLinkState::kLinked;
        }
      }
      project.assets.push_back(std::move(asset));
    }
  }

  if (json.contains("orderedAssetIds") && json["orderedAssetIds"].is_array()) {
    for (const Json& id : json["orderedAssetIds"]) {
      if (id.is_string()) {
        project.ordered_asset_ids.push_back(id.get<std::string>());
      }
    }
  }
  if (json.contains("selectedAssetIds") && json["selectedAssetIds"].is_array()) {
    for (const Json& id : json["selectedAssetIds"]) {
      if (id.is_string()) {
        project.selected_asset_ids.push_back(id.get<std::string>());
      }
    }
  }

  if (json.contains("recipes") && json["recipes"].is_object()) {
    const Json& recipes = json["recipes"];
    if (recipes.contains("collage")) {
      const auto recipe = recipe_from_json(recipes["collage"]);
      if (!recipe.ok()) {
        return recipe.error();
      }
      project.recipes.collage = *recipe;
      if (recipes["collage"].contains("pageOptions")) {
        auto options = parse_page_options(recipes["collage"]["pageOptions"]);
        if (!options.ok()) {
          return options.error();
        }
        project.recipes.collage_page_options = std::move(*options);
      }
    }
    if (recipes.contains("cover") && recipes["cover"].is_object()) {
      const Json& cover = recipes["cover"];
      project.recipes.cover_canvas_paper = cover.value("canvasPaper", std::string("A4"));
      project.recipes.cover_book_paper = cover.value("bookPaper", std::string("A4"));
      project.recipes.cover_book_landscape = cover.value("bookLandscape", true);
      project.recipes.cover_show_flap = cover.value("showFlap", true);
      project.recipes.cover_spine_width_mm = cover.value("spineWidthMm", 10.0);
      project.recipes.cover_dpi = cover.value("dpi", 300);
      project.recipes.cover_puzzle_mode = cover.value("puzzleMode", false);
      project.recipes.cover_double_export = cover.value("doubleExport", false);
      project.recipes.cover_crop_marks = cover.value("cropMarks", false);
      project.recipes.cover_spine_color = cover.value("spineColor", std::string("#cccccc"));
    }
  }

  // Keep any field this schema does not know, so saving does not destroy it.
  static const std::vector<std::string> kKnown = {
      "schemaVersion", "projectId", "title", "activeWorkspace", "assets",
      "orderedAssetIds", "selectedAssetIds", "recipes",
  };
  Json extra = Json::object();
  for (auto it = json.begin(); it != json.end(); ++it) {
    if (std::find(kKnown.begin(), kKnown.end(), it.key()) == kKnown.end()) {
      extra[it.key()] = it.value();
    }
  }
  if (!extra.empty()) {
    project.preserved_unknown_json = extra.dump();
  }

  if (result.missing_asset_count > 0) {
    result.warnings.push_back("有 " + std::to_string(result.missing_asset_count) +
                              " 个源文件缺失，需要重新定位后才能导出。");
  }
  if (result.changed_asset_count > 0) {
    result.warnings.push_back("有 " + std::to_string(result.changed_asset_count) +
                              " 个源文件在保存后被修改，导出前请确认。");
  }
  return result;
}

core::Result<MigrationResult> migrate_legacy_config(const std::string& utf8_path) {
  const auto raw = adapters::win32::read_file(utf8_path);
  if (!raw.ok()) {
    return raw.error();
  }
  // The legacy program wrote UTF-8 with a BOM in some builds (utf-8-sig); strip it.
  std::string text(raw->begin(), raw->end());
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  return migrate_legacy_config_text(text);
}

core::Result<MigrationResult> migrate_legacy_config_text(const std::string& json_text) {
  const Json json = Json::parse(json_text, nullptr, false);
  if (json.is_discarded() || !json.is_object()) {
    return invalid("旧版配置文件不是合法的 JSON 对象。");
  }

  MigrationResult result;
  // The legacy config is the `utils.DEFAULT_CONFIG` shape, so that is the recorded origin.
  result.origin = core::RecipeDefaults::kShippedConfigJson;
  result.recipes.collage = core::legacy_defaults(result.origin);

  auto note = [&](const std::string& field, const std::string& from, const std::string& to,
                  const std::string& reason) {
    result.notes.push_back(MigrationNote{field, from, to, reason});
  };

  // Strings that should be numbers: the legacy file stored some values as strings
  // (`cover_spine_width": "10"`), and reading them as-is would silently use the default.
  auto read_int_lenient = [&](const char* key, std::int32_t& target, const char* field) {
    if (!json.contains(key)) {
      return;
    }
    const Json& value = json[key];
    if (value.is_number_integer()) {
      target = value.get<std::int32_t>();
      return;
    }
    if (value.is_string()) {
      try {
        const int parsed = std::stoi(value.get<std::string>());
        note(field, value.dump(), std::to_string(parsed), "旧配置把数字存成了字符串，已转换。");
        target = parsed;
      } catch (const std::exception&) {
        result.warnings.push_back(std::string(field) + " 的字符串值无法解析为数字，保留默认值。");
      }
      return;
    }
    result.warnings.push_back(std::string(field) + " 的类型无法识别，保留默认值。");
  };

  auto read_bool_lenient = [&](const char* key, bool& target, const char* field) {
    if (!json.contains(key)) {
      return;
    }
    const Json& value = json[key];
    if (value.is_boolean()) {
      target = value.get<bool>();
      return;
    }
    if (value.is_string()) {
      const std::string text = value.get<std::string>();
      const bool parsed = (text == "true" || text == "1");
      note(field, value.dump(), parsed ? "true" : "false",
           "旧配置把布尔值存成了字符串，已转换。");
      target = parsed;
      return;
    }
    result.warnings.push_back(std::string(field) + " 的类型无法识别，保留默认值。");
  };

  // Paper and enumerations: unknown values fall back to the legacy default WITH a note,
  // because silently keeping an unknown paper would produce a wrong canvas size.
  if (json.contains("paper") && json["paper"].is_string()) {
    const std::string paper = json["paper"].get<std::string>();
    if (core::find_paper(paper) != nullptr) {
      result.recipes.collage.paper = paper;
    } else {
      note("paper", paper, result.recipes.collage.paper, "旧配置中的纸张规格不被识别。");
    }
  }

  if (json.contains("orientation") && json["orientation"].is_string()) {
    const std::string text = json["orientation"].get<std::string>();
    core::Orientation parsed;
    if (core::parse_orientation(text, parsed)) {
      result.recipes.collage.orientation = parsed;
    } else {
      note("orientation", text, core::orientation_name(result.recipes.collage.orientation),
           "旧配置中的方向值不被识别。");
    }
  }

  if (json.contains("mode") && json["mode"].is_string()) {
    const std::string text = json["mode"].get<std::string>();
    core::ReadingMode parsed;
    if (core::parse_reading_mode(text, parsed)) {
      result.recipes.collage.reading_mode = parsed;
    } else {
      note("mode", text, core::reading_mode_name(result.recipes.collage.reading_mode),
           "旧配置中的阅读方向不被识别。");
    }
  }

  // The legacy task names: `batch_task_list` may contain the Chinese labels or the stable
  // ids, and both must migrate.
  if (json.contains("base_mode") && json["base_mode"].is_string()) {
    const std::string text = json["base_mode"].get<std::string>();
    core::BaseMode parsed;
    if (core::parse_base_mode(text, parsed)) {
      result.recipes.collage.base_mode = parsed;
    } else {
      note("base_mode", text, core::base_mode_label(result.recipes.collage.base_mode),
           "旧配置中的装订方式不被识别。");
    }
  }
  if (json.contains("print_order") && json["print_order"].is_string()) {
    const std::string text = json["print_order"].get<std::string>();
    core::PrintOrder parsed;
    if (core::parse_print_order(text, parsed)) {
      result.recipes.collage.print_order = parsed;
    } else {
      note("print_order", text, core::print_order_label(result.recipes.collage.print_order),
           "旧配置中的打印顺序不被识别。");
    }
  }

  read_int_lenient("margin", result.recipes.collage.margin, "margin");
  read_int_lenient("spacing", result.recipes.collage.spacing, "spacing");
  read_int_lenient("dpi", result.recipes.collage.dpi, "dpi");
  read_int_lenient("threads", result.recipes.collage.threads, "threads");
  read_int_lenient("page_font_size", result.recipes.collage.page_font_size, "page_font_size");
  read_int_lenient("page_offset_x", result.recipes.collage.page_offset_x, "page_offset_x");
  read_int_lenient("page_offset_y", result.recipes.collage.page_offset_y, "page_offset_y");
  read_int_lenient("sheets_per_group", result.recipes.collage.sheets_per_group,
                   "sheets_per_group");
  read_int_lenient("name_digits", result.recipes.collage.name_digits, "name_digits");
  read_int_lenient("start_num", result.recipes.collage.start_num, "start_num");

  read_bool_lenient("fill_blank", result.recipes.collage.fill_blank, "fill_blank");
  read_bool_lenient("show_page_num", result.recipes.collage.show_page_num, "show_page_num");
  read_bool_lenient("show_guides", result.recipes.collage.show_guides, "show_guides");

  if (json.contains("font_path") && json["font_path"].is_string()) {
    result.recipes.collage.font_path = json["font_path"].get<std::string>();
  }
  // The legacy export always wrote PNG; a migrated extension preference is recorded rather
  // than honoured, which the compatibility report explains.
  if (json.contains("ext") && json["ext"].is_string()) {
    const std::string ext = json["ext"].get<std::string>();
    if (ext != ".png") {
      note("ext", ext, ".png", "旧版界面提供扩展名选项，但实际导出始终为 PNG。");
    }
    result.recipes.collage.extension = ".png";
  }

  // Cover settings.
  if (json.contains("cover_canvas_paper") && json["cover_canvas_paper"].is_string()) {
    result.recipes.cover_canvas_paper = json["cover_canvas_paper"].get<std::string>();
  }
  if (json.contains("cover_book_paper") && json["cover_book_paper"].is_string()) {
    result.recipes.cover_book_paper = json["cover_book_paper"].get<std::string>();
  }
  if (json.contains("cover_book_orientation") && json["cover_book_orientation"].is_string()) {
    result.recipes.cover_book_landscape =
        json["cover_book_orientation"].get<std::string>() == "landscape";
  }
  if (json.contains("cover_show_flap") && json["cover_show_flap"].is_boolean()) {
    result.recipes.cover_show_flap = json["cover_show_flap"].get<bool>();
  }
  if (json.contains("cover_spine_width")) {
    const Json& value = json["cover_spine_width"];
    if (value.is_string()) {
      try {
        const double parsed = std::stod(value.get<std::string>());
        note("cover_spine_width", value.dump(), std::to_string(parsed),
             "旧配置把书脊宽度存成了字符串，已转换。");
        result.recipes.cover_spine_width_mm = parsed;
      } catch (const std::exception&) {
        result.warnings.push_back("cover_spine_width 无法解析为数字，保留默认值。");
      }
    } else if (value.is_number()) {
      result.recipes.cover_spine_width_mm = value.get<double>();
    }
  }
  if (json.contains("cover_dpi")) {
    const Json& value = json["cover_dpi"];
    if (value.is_string()) {
      try {
        result.recipes.cover_dpi = std::stoi(value.get<std::string>());
      } catch (const std::exception&) {
        result.warnings.push_back("cover_dpi 无法解析为数字，保留默认值。");
      }
    } else if (value.is_number_integer()) {
      result.recipes.cover_dpi = value.get<int>();
    }
  }
  if (json.contains("cover_puzzle_mode") && json["cover_puzzle_mode"].is_boolean()) {
    result.recipes.cover_puzzle_mode = json["cover_puzzle_mode"].get<bool>();
  }
  if (json.contains("cover_double_export") && json["cover_double_export"].is_boolean()) {
    result.recipes.cover_double_export = json["cover_double_export"].get<bool>();
  }
  if (json.contains("cover_show_crop_marks") && json["cover_show_crop_marks"].is_boolean()) {
    result.recipes.cover_crop_marks = json["cover_show_crop_marks"].get<bool>();
  }
  if (json.contains("spine_color") && json["spine_color"].is_string()) {
    result.recipes.cover_spine_color = json["spine_color"].get<std::string>();
  }

  // Preserve everything not mapped, so a future schema can use it.
  static const std::vector<std::string> kMapped = {
      "paper", "orientation", "mode", "base_mode", "print_order", "margin", "spacing",
      "dpi", "threads", "page_font_size", "page_offset_x", "page_offset_y",
      "sheets_per_group", "name_digits", "start_num", "fill_blank", "show_page_num",
      "show_guides", "font_path", "ext", "cover_canvas_paper", "cover_book_paper",
      "cover_book_orientation", "cover_show_flap", "cover_spine_width", "cover_dpi",
      "cover_puzzle_mode", "cover_double_export", "cover_show_crop_marks", "spine_color",
  };
  Json extra = Json::object();
  for (auto it = json.begin(); it != json.end(); ++it) {
    if (std::find(kMapped.begin(), kMapped.end(), it.key()) == kMapped.end()) {
      extra[it.key()] = it.value();
    }
  }
  if (!extra.empty()) {
    result.preserved_json = extra.dump();
  }

  // The shipped config and utils.DEFAULT_CONFIG differ from CollageSettings defaults; say
  // so once rather than letting the user wonder why numbers changed.
  const auto settings_defaults = core::legacy_defaults(core::RecipeDefaults::kSettingsDataclass);
  if (result.recipes.collage.orientation != settings_defaults.orientation) {
    result.warnings.push_back(
        "旧版三处默认值并不一致（config.json / DEFAULT_CONFIG / CollageSettings）；"
        "本次迁移以 config.json 为准，方向为 " +
        std::string(core::orientation_name(result.recipes.collage.orientation)) + "。");
  }

  const auto validated = core::validate_recipe(result.recipes.collage);
  if (!validated.ok()) {
    return validated.error();
  }
  result.recipes.collage = core::normalise(result.recipes.collage);
  return result;
}

}  // namespace ccs::app

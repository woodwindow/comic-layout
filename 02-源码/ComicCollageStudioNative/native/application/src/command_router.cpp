#include "ccs/app/command_router.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "ccs/adapters/d2d_renderer.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/batch_pipeline.h"
#include "ccs/app/cover_and_organize.h"
#include "ccs/app/export_services.h"
#include "ccs/app/project_store.h"
#include "ccs/app/print_plan.h"
#include "ccs/adapters/pdfium_pdf.h"
#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/core/asset_scan.h"
#include "ccs/core/imposition.h"
#include "ccs/core/layout.h"
#include "ccs/core/recipe.h"
#include "ccs/ports/image_encode.h"
#include "ccs/protocol/message.h"

namespace ccs::app {
namespace {

// Snapshot of the running application identity, reported by app.initialize.
constexpr const char* kAppVersion = "0.1.0";

// Convert a core Result error into the router's error JSON.  Used so every failure path
// produces the same envelope shape.
Json error_body(const core::Error& error) {
  Json body;
  body["code"] = core::error_code_name(error.code);
  body["message"] = error.message;
  if (!error.details.empty()) {
    body["details"] = error.details;
  }
  body["retryable"] = error.retryable;
  return body;
}

std::string require_string(const Json& params, const char* key, core::Error& error) {
  if (!params.contains(key) || !params[key].is_string()) {
    error = core::Error::make(core::ErrorCode::kInvalidArgument,
                              std::string("缺少参数：") + key);
    return {};
  }
  return params[key].get<std::string>();
}

std::int32_t optional_int(const Json& params, const char* key, std::int32_t fallback) {
  if (params.contains(key) && params[key].is_number_integer()) {
    return params[key].get<std::int32_t>();
  }
  return fallback;
}

bool optional_bool(const Json& params, const char* key, bool fallback) {
  if (params.contains(key) && params[key].is_boolean()) {
    return params[key].get<bool>();
  }
  return fallback;
}

Json collage_params(const Json& params) {
  Json settings = params;
  if (params.contains("recipe") && params["recipe"].is_object()) {
    settings.update(params["recipe"]);
  }
  return settings;
}

core::Result<core::ImpositionOptions> imposition_options_from_params(const Json& params) {
  core::ImpositionOptions options;
  options.batch_compatible = optional_bool(params, "batchCompatible", false);
  if (params.contains("pageOptions")) {
    auto pages = parse_page_options(params["pageOptions"]);
    if (!pages.ok()) {
      return pages.error();
    }
    options.page_options = std::move(*pages);
  }
  return options;
}

// Build a collage recipe from protocol params, rejecting unknown enumerations.
core::Result<core::CollageRecipe> recipe_from_params(const Json& params) {
  core::CollageRecipe recipe;
  recipe.imposition_version = core::ImpositionVersion::kCorrected;
  if (params.contains("impositionVersion") &&
      (!params["impositionVersion"].is_string() ||
       !core::parse_imposition_version(params["impositionVersion"].get<std::string>(),
                                       recipe.imposition_version))) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "排页版本必须为 legacy 或 corrected。");
  }

  if (params.contains("paper")) {
    if (!params["paper"].is_string()) {
      return core::Error::make(core::ErrorCode::kInvalidArgument, "paper 必须是字符串。");
    }
    recipe.paper = params["paper"].get<std::string>();
    if (core::find_paper(recipe.paper) == nullptr) {
      return core::Error::make(core::ErrorCode::kInvalidArgument,
                               "未知的纸张规格：" + recipe.paper);
    }
  }
  if (params.contains("orientation")) {
    if (!core::parse_orientation(params["orientation"].get<std::string>(), recipe.orientation)) {
      return core::Error::make(core::ErrorCode::kInvalidArgument,
                               "方向必须是 landscape 或 portrait。");
    }
  }
  if (params.contains("readingDirection")) {
    if (!core::parse_reading_mode(params["readingDirection"].get<std::string>(),
                                  recipe.reading_mode)) {
      return core::Error::make(core::ErrorCode::kInvalidArgument,
                               "阅读方向必须是 japanese 或 chinese。");
    }
  }
  if (params.contains("baseMode")) {
    if (!core::parse_base_mode(params["baseMode"].get<std::string>(), recipe.base_mode)) {
      return core::Error::make(core::ErrorCode::kInvalidArgument,
                               "装订方式必须是 自然顺序／骑马钉／单页装订（竖版）。");
    }
  }
  if (params.contains("printOrder")) {
    if (!core::parse_print_order(params["printOrder"].get<std::string>(), recipe.print_order)) {
      return core::Error::make(core::ErrorCode::kInvalidArgument,
                               "打印顺序必须是 正常顺序／双页打印／单页打印。");
    }
  }

  recipe.margin = optional_int(params, "margin", recipe.margin);
  recipe.spacing = optional_int(params, "spacing", recipe.spacing);
  recipe.page_font_size = optional_int(params, "pageFontSize", recipe.page_font_size);
  recipe.page_offset_x = optional_int(params, "pageOffsetX", recipe.page_offset_x);
  recipe.page_offset_y = optional_int(params, "pageOffsetY", recipe.page_offset_y);
  recipe.dpi = optional_int(params, "dpi", recipe.dpi);
  recipe.threads = optional_int(params, "threads", recipe.threads);
  if (params.contains("extension") && params["extension"].is_string()) {
    recipe.extension = params["extension"].get<std::string>();
  }
  recipe.sheets_per_group = optional_int(params, "sheetsPerGroup", recipe.sheets_per_group);
  recipe.name_digits = optional_int(params, "nameDigits", recipe.name_digits);
  recipe.start_num = optional_int(params, "startNumber", recipe.start_num);
  recipe.fill_blank = optional_bool(params, "fillBlank", recipe.fill_blank);
  recipe.show_page_num = optional_bool(params, "showPageNumbers", recipe.show_page_num);
  recipe.show_guides = optional_bool(params, "showGuides", recipe.show_guides);
  if (params.contains("fontPath") && params["fontPath"].is_string()) {
    recipe.font_path = params["fontPath"].get<std::string>();
  }

  const auto validated = core::validate_recipe(recipe);
  if (!validated.ok()) {
    return validated.error();
  }
  return core::normalise(recipe);
}

core::Result<PipelineOptions> pipeline_options_from_params(const Json& params) {
  const auto settings = collage_params(params);
  const auto recipe = recipe_from_params(settings);
  if (!recipe.ok()) {
    return recipe.error();
  }
  const auto print_options = imposition_options_from_params(settings);
  if (!print_options.ok()) {
    return print_options.error();
  }
  PipelineOptions options;
  options.collage = *recipe;
  options.pdf_export_dpi = optional_int(settings, "pdfExportDpi", 300);
  options.batch_compatible = print_options->batch_compatible;
  options.page_options = print_options->page_options;
  if (settings.contains("bookPaths")) {
    const Json& paths = settings["bookPaths"];
    if (!paths.is_array() || paths.empty()) {
      return core::Error::make(core::ErrorCode::kInvalidArgument, "请选择至少一本书。");
    }
    options.book_paths.emplace();
    for (const Json& item : paths) {
      if (!item.is_string() || item.get_ref<const std::string&>().empty()) {
        return core::Error::make(core::ErrorCode::kInvalidArgument, "bookPaths 必须为书籍路径数组。");
      }
      options.book_paths->push_back(item.get<std::string>());
    }
  }
  return options;
}

// An IImageSource over the real decoder, used for preview rendering.
class DecoderImageSource final : public ports::IImageSource {
 public:
  explicit DecoderImageSource(adapters::WicImageDecoder& decoder) : decoder_(decoder) {}

  [[nodiscard]] core::Result<ports::RgbaImage> fetch(const std::string& asset_id,
                                                     std::int32_t max_dimension) override {
    ports::DecodeOptions options;
    options.apply_exif = true;
    options.max_dimension = max_dimension;
    return decoder_.decode(asset_id, options);
  }

 private:
  adapters::WicImageDecoder& decoder_;
};

}  // namespace

CommandRouter::CommandRouter(std::shared_ptr<JobManager> jobs, EventSink sink,
                             FolderPicker picker, FilePicker file_picker)
    : jobs_(std::move(jobs)),
      sink_(std::move(sink)),
      picker_(std::move(picker)),
      file_picker_(std::move(file_picker)) {
  if (jobs_ != nullptr) {
    jobs_->set_callback([this](const JobSnapshot& snapshot) {
      if (!sink_) {
        return;
      }
      Json event;
      event["event"] = job_state_is_terminal(snapshot.state) ? "job.finished" : "job.progress";
      event["sequence"] = snapshot.sequence;
      event["jobId"] = snapshot.job_id;
      Json payload;
      payload["operation"] = snapshot.operation;
      payload["state"] = job_state_name(snapshot.state);
      payload["phase"] = snapshot.phase;
      payload["completed"] = snapshot.completed;
      // An unknown total must serialise as null, never as 0.
      if (snapshot.total < 0) {
        payload["total"] = nullptr;
      } else {
        payload["total"] = snapshot.total;
      }
      if (snapshot.state == JobState::kFailed || snapshot.state == JobState::kCancelled ||
          snapshot.state == JobState::kPartial) {
        if (!snapshot.outcome.error.message.empty()) {
          payload["error"] = error_body(snapshot.outcome.error);
        }
      }
      // Warnings and per-item results travel with the event too, otherwise a page that
      // only listens to events (rather than polling jobs.get) would never learn why a job
      // was partial.
      if (!snapshot.outcome.warnings.empty()) {
        Json warnings = Json::array();
        for (const std::string& warning : snapshot.outcome.warnings) {
          warnings.push_back(warning);
        }
        payload["warnings"] = std::move(warnings);
      }
      if (!snapshot.outcome.items.empty()) {
        Json items = Json::array();
        for (const JobItemResult& item : snapshot.outcome.items) {
          Json entry{{"source", item.source}, {"state", item.state}};
          if (!item.destination.empty()) {
            entry["destination"] = item.destination;
          }
          if (!item.message.empty()) {
            entry["message"] = item.message;
          }
          items.push_back(std::move(entry));
        }
        payload["items"] = std::move(items);
      }
      if (!snapshot.outcome.produced_paths.empty()) {
        payload["producedPaths"] = snapshot.outcome.produced_paths;
      }
      if (!snapshot.outcome.artifact_set_id.empty()) {
        payload["artifactSetId"] = snapshot.outcome.artifact_set_id;
      }
      event["payload"] = std::move(payload);
      sink_(event);
    });
  }
}

CommandRouter::~CommandRouter() = default;

std::vector<std::string> CommandRouter::supported_methods() {
  return {
      "app.initialize",
      "dialogs.selectDirectory",
      "dialogs.selectFiles",
      "grants.list",
      "shell.openDirectory",
      "files.list",
      "assets.scan",
      "batch.preflight",
      "covers.preview",
      "organize.scan",
      "organize.plan",
      "plans.buildImposition",
      "plans.buildCanvas",
      "previews.request",
      "previews.thumbnail",
      "jobs.start",
      "jobs.get",
      "jobs.cancel",
      "jobs.list",
      "outputs.preflight",
      "outputs.recover",
      "projects.save",
      "projects.load",
      "settings.migrateLegacy",
  };
}

core::Result<Grant> CommandRouter::add_grant(const std::string& utf8_path,
                                             const std::string& purpose) {
  const auto absolute = adapters::win32::absolute_path(utf8_path, true);
  if (!absolute.ok()) {
    return absolute.error();
  }
  if (!adapters::win32::is_directory(*absolute)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "所选目录不存在。", *absolute);
  }
  std::lock_guard<std::mutex> lock(grants_mutex_);
  Grant grant;
  grant.grant_id = "grant-" + std::to_string(++next_grant_);
  grant.utf8_path = *absolute;
  grant.purpose = purpose;
  grants_[grant.grant_id] = grant;
  return grant;
}

core::Result<std::string> CommandRouter::resolve_grant(const std::string& grant_id) const {
  std::lock_guard<std::mutex> lock(grants_mutex_);
  const auto found = grants_.find(grant_id);
  if (found == grants_.end()) {
    // Refusing an unknown id is the whole point: the page cannot name arbitrary paths.
    return core::Error::make(core::ErrorCode::kPermissionDenied, "目录授权无效或已失效。",
                             "grantId=" + grant_id);
  }
  return found->second.utf8_path;
}

core::Result<FileGrant> CommandRouter::add_file_grant(const std::string& utf8_path,
                                                       const std::string& purpose) {
  const auto absolute = adapters::win32::absolute_path(utf8_path, true);
  if (!absolute.ok()) {
    return absolute.error();
  }
  if (!adapters::win32::is_file(*absolute)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "所选文件不存在。", *absolute);
  }
  std::lock_guard<std::mutex> lock(files_mutex_);
  FileGrant grant;
  grant.file_id = "file-" + std::to_string(++next_file_);
  grant.utf8_path = *absolute;
  grant.purpose = purpose;
  files_[grant.file_id] = grant;
  return grant;
}

core::Result<std::string> CommandRouter::resolve_file_grant(const std::string& file_id) const {
  std::lock_guard<std::mutex> lock(files_mutex_);
  const auto found = files_.find(file_id);
  if (found == files_.end()) {
    return core::Error::make(core::ErrorCode::kPermissionDenied, "文件授权无效或已失效。",
                             "fileId=" + file_id);
  }
  return found->second.utf8_path;
}

std::string CommandRouter::handle(const std::string& request_json) {
  const auto parsed = protocol::parse_request(request_json);
  if (!parsed.ok()) {
    return protocol::to_json_string(
        protocol::make_failure("", core::error_code_name(parsed.error().code),
                               parsed.error().message));
  }

  Json result = dispatch(parsed->method, parsed->params);
  if (result.contains("__error")) {
    Json error = result["__error"];
    protocol::Response response;
    response.request_id = parsed->request_id;
    response.ok = false;
    protocol::ResponseError converted;
    converted.code = error.value("code", "INTERNAL_ERROR");
    converted.message = error.value("message", "未知错误");
    converted.details = error.value("details", "");
    converted.retryable = error.value("retryable", false);
    response.error = std::move(converted);
    return protocol::to_json_string(response);
  }
  return protocol::to_json_string(protocol::make_success(parsed->request_id, std::move(result)));
}

Json CommandRouter::projects_save(const Json& params) {
  core::Error error;
  const std::string path = require_string(params, "path", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  // The project is described by the same field names the protocol already uses, so the
  // page does not need a second serialisation format.
  Project project;
  project.schema_version = std::to_string(kProjectSchemaVersion);
  project.project_id = params.value("projectId", std::string("project-1"));
  project.title = params.value("title", std::string());
  project.active_workspace = params.value("activeWorkspace", std::string("sort"));

  const auto settings = collage_params(params);
  const auto recipe = recipe_from_params(settings);
  if (!recipe.ok()) {
    return Json{{"__error", error_body(recipe.error())}};
  }
  project.recipes.collage = *recipe;
  const auto options = imposition_options_from_params(settings);
  if (!options.ok()) {
    return Json{{"__error", error_body(options.error())}};
  }
  project.recipes.collage_page_options = options->page_options;
  project.recipes.cover_canvas_paper = params.value("canvasPaper", std::string("A4"));
  project.recipes.cover_book_paper = params.value("bookPaper", std::string("A4"));
  project.recipes.cover_book_landscape = optional_bool(params, "bookLandscape", true);
  project.recipes.cover_show_flap = optional_bool(params, "showFlap", true);
  project.recipes.cover_spine_width_mm = params.value("spineWidthMm", 10.0);
  project.recipes.cover_dpi = optional_int(params, "coverDpi", 300);
  project.recipes.cover_puzzle_mode = optional_bool(params, "puzzleMode", false);
  project.recipes.cover_double_export = optional_bool(params, "doubleExport", false);
  project.recipes.cover_crop_marks = optional_bool(params, "cropMarks", false);
  project.recipes.cover_spine_color = params.value("spineColor", std::string("#cccccc"));

  const auto project_path = adapters::win32::absolute_path(path, true);
  if (!project_path.ok()) {
    return Json{{"__error", error_body(project_path.error())}};
  }
  if (params.contains("originalFileId")) {
    const std::string original_id = require_string(params, "originalFileId", error);
    if (!error.message.empty()) {
      return Json{{"__error", error_body(error)}};
    }
    const auto original = resolve_file_grant(original_id);
    if (!original.ok()) {
      return Json{{"__error", error_body(original.error())}};
    }

    const auto original_key = adapters::win32::canonical_key(*original);
    const auto target_key = adapters::win32::canonical_key(*project_path);
    const bool equal_path = original_key.ok() && target_key.ok() && *original_key == *target_key;

    // Project aliases can have different path text while naming one existing file.
    const auto original_wide = adapters::win32::to_wide(*original);
    const auto target_wide = adapters::win32::to_wide(*project_path);
    std::error_code filesystem_error;
    const bool equal_file = original_wide.ok() && target_wide.ok() &&
        std::filesystem::equivalent(*original_wide, *target_wide, filesystem_error);
    if (equal_path || equal_file) {
      return Json{{"__error", error_body(core::Error::make(core::ErrorCode::kOutputConflict,
                                  "另存项目必须使用不同的文件名或位置。", *project_path))}};
    }
  }
  if (params.contains("assets") && params["assets"].is_array()) {
    const std::string directory = adapters::win32::parent_path(*project_path);
    for (const Json& item : params["assets"]) {
      if (!item.is_object() || !item.contains("path")) {
        continue;
      }
      const auto absolute_path = adapters::win32::absolute_path(item["path"].get<std::string>(), true);
      if (!absolute_path.ok()) {
        return Json{{"__error", error_body(absolute_path.error())}};
      }
      const std::string& absolute = *absolute_path;
      ProjectAssetRef ref;
      ref.asset_id = item.value("assetId", adapters::win32::file_name(absolute));
      ref.display_name = item.value("name", adapters::win32::file_name(absolute));
      ref.width = item.value("width", 0);
      ref.height = item.value("height", 0);
      // Store the relative form when the asset sits beside the project, so moving the
      // folder keeps the project valid.
      const auto under = adapters::win32::is_same_or_under(absolute, directory);
      if (under.ok() && *under) {
        const bool root = !directory.empty() && (directory.back() == '\\' || directory.back() == '/');
        ref.relative_path = absolute.substr(directory.size() + (root ? 0 : 1));
        ref.absolute = false;
      } else {
        ref.relative_path = absolute;
        ref.absolute = true;
      }
      const auto stat = adapters::win32::stat_path(absolute);
      if (stat.ok()) {
        ref.size_bytes = stat->size_bytes;
        ref.modified_ticks = stat->modified_ticks;
      }
      project.assets.push_back(std::move(ref));
    }
  }
  if (params.contains("orderedAssetIds") && params["orderedAssetIds"].is_array()) {
    for (const Json& id : params["orderedAssetIds"]) {
      if (id.is_string()) {
        project.ordered_asset_ids.push_back(id.get<std::string>());
      }
    }
  }
  if (params.contains("selectedAssetIds") && params["selectedAssetIds"].is_array()) {
    for (const Json& id : params["selectedAssetIds"]) {
      if (id.is_string()) {
        project.selected_asset_ids.push_back(id.get<std::string>());
      }
    }
  }

  const auto saved = save_project(*project_path, project);
  if (!saved.ok()) {
    return Json{{"__error", error_body(saved.error())}};
  }
  return Json{{"saved", true}, {"path", path},
              {"assetCount", project.assets.size()}};
}

Json CommandRouter::projects_load(const Json& params) {
  core::Error error;
  const std::string path = require_string(params, "path", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto project_path = adapters::win32::absolute_path(path, false);
  if (!project_path.ok()) {
    return Json{{"__error", error_body(project_path.error())}};
  }
  const auto loaded = load_project(*project_path);
  if (!loaded.ok()) {
    return Json{{"__error", error_body(loaded.error())}};
  }
  const Project& project = loaded->project;

  Json assets = Json::array();
  for (const ProjectAssetRef& ref : project.assets) {
    Json entry;
    entry["assetId"] = ref.asset_id;
    entry["displayName"] = ref.display_name;
    entry["width"] = ref.width;
    entry["height"] = ref.height;
    entry["sizeBytes"] = ref.size_bytes;
    entry["modifiedTicks"] = ref.modified_ticks;
    entry["relativePath"] = ref.relative_path;
    const std::string asset_path = ref.absolute ? ref.relative_path : adapters::win32::join_path(
        adapters::win32::parent_path(*project_path), ref.relative_path);
    const auto absolute = adapters::win32::absolute_path(asset_path, true);
    entry["path"] = absolute.ok() ? *absolute : asset_path;
    entry["directorySourcePath"] = adapters::win32::parent_path(entry["path"].get<std::string>());
    entry["fileId"] = nullptr;
    if (ref.link_state != AssetLinkState::kMissing &&
        core::scan_accepts_name(core::ScanPolicy::kGeneralNatural,
                                adapters::win32::file_name(asset_path))) {
      const auto file = add_file_grant(asset_path, "projectAsset");
      if (file.ok()) {
        entry["fileId"] = file->file_id;
      }
    }
    switch (ref.link_state) {
      case AssetLinkState::kLinked:
        entry["linkState"] = "linked";
        break;
      case AssetLinkState::kMissing:
        entry["linkState"] = "missing";
        break;
      case AssetLinkState::kChanged:
        entry["linkState"] = "changed";
        break;
    }
    assets.push_back(std::move(entry));
  }

  Json warnings = Json::array();
  for (const std::string& warning : loaded->warnings) {
    warnings.push_back(warning);
  }

  // Report the recipe in the same shape the protocol already uses for collage params, so
  // the page can hand it straight back to plans.buildImposition.
  const core::CollageRecipe& recipe = project.recipes.collage;
  const Json collage = Json{{"paper", recipe.paper},
                            {"orientation", core::orientation_name(recipe.orientation)},
                            {"readingDirection", core::reading_mode_name(recipe.reading_mode)},
                            {"baseMode", core::base_mode_label(recipe.base_mode)},
                            {"printOrder", core::print_order_label(recipe.print_order)},
                            {"impositionVersion", core::imposition_version_name(recipe.imposition_version)},
                            {"pageOptions", page_options_json(project.recipes.collage_page_options)},
                            {"margin", recipe.margin},
                            {"spacing", recipe.spacing},
                            {"pageFontSize", recipe.page_font_size},
                            {"pageOffsetX", recipe.page_offset_x},
                            {"pageOffsetY", recipe.page_offset_y},
                            {"dpi", recipe.dpi},
                            {"sheetsPerGroup", recipe.sheets_per_group},
                            {"nameDigits", recipe.name_digits},
                            {"startNumber", recipe.start_num},
                            {"fillBlank", recipe.fill_blank},
                            {"showPageNumbers", recipe.show_page_num},
                            {"showGuides", recipe.show_guides},
                            {"fontPath", recipe.font_path},
                            {"threads", recipe.threads},
                            {"extension", recipe.extension}};
  const Json cover = Json{{"canvasPaper", project.recipes.cover_canvas_paper},
                          {"bookPaper", project.recipes.cover_book_paper},
                          {"bookLandscape", project.recipes.cover_book_landscape},
                          {"showFlap", project.recipes.cover_show_flap},
                          {"spineWidthMm", project.recipes.cover_spine_width_mm},
                          {"dpi", project.recipes.cover_dpi},
                          {"puzzleMode", project.recipes.cover_puzzle_mode},
                          {"doubleExport", project.recipes.cover_double_export},
                          {"cropMarks", project.recipes.cover_crop_marks},
                          {"spineColor", project.recipes.cover_spine_color}};

  return Json{
      {"schemaVersion", project.schema_version},
      {"projectId", project.project_id},
      {"title", project.title},
      {"activeWorkspace", project.active_workspace},
      {"assets", assets},
      {"orderedAssetIds", project.ordered_asset_ids},
      {"selectedAssetIds", project.selected_asset_ids},
      {"missingAssetCount", loaded->missing_asset_count},
      {"changedAssetCount", loaded->changed_asset_count},
      {"warnings", warnings},
      {"recipes", Json{{"collage", collage}, {"cover", cover}}},
  };
}

Json CommandRouter::settings_migrate_legacy(const Json& params) {
  core::Error error;
  const std::string path = require_string(params, "path", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto migrated = migrate_legacy_config(path);
  if (!migrated.ok()) {
    return Json{{"__error", error_body(migrated.error())}};
  }

  Json notes = Json::array();
  for (const MigrationNote& note : migrated->notes) {
    notes.push_back(Json{{"field", note.field},
                         {"from", note.from},
                         {"to", note.to},
                         {"reason", note.reason}});
  }
  Json warnings = Json::array();
  for (const std::string& warning : migrated->warnings) {
    warnings.push_back(warning);
  }

  const core::CollageRecipe& recipe = migrated->recipes.collage;
  return Json{
      {"collage", Json{{"paper", recipe.paper},
                       {"orientation", core::orientation_name(recipe.orientation)},
                       {"readingDirection", core::reading_mode_name(recipe.reading_mode)},
                       {"baseMode", core::base_mode_label(recipe.base_mode)},
                       {"printOrder", core::print_order_label(recipe.print_order)},
                       {"margin", recipe.margin},
                       {"spacing", recipe.spacing},
                       {"pageFontSize", recipe.page_font_size},
                       {"pageOffsetX", recipe.page_offset_x},
                       {"pageOffsetY", recipe.page_offset_y},
                       {"dpi", recipe.dpi},
                       {"sheetsPerGroup", recipe.sheets_per_group},
                       {"fillBlank", recipe.fill_blank},
                       {"showPageNumbers", recipe.show_page_num},
                       {"showGuides", recipe.show_guides}}},
      {"cover", Json{{"canvasPaper", migrated->recipes.cover_canvas_paper},
                     {"bookPaper", migrated->recipes.cover_book_paper},
                     {"bookLandscape", migrated->recipes.cover_book_landscape},
                     {"showFlap", migrated->recipes.cover_show_flap},
                     {"spineWidthMm", migrated->recipes.cover_spine_width_mm},
                     {"dpi", migrated->recipes.cover_dpi},
                     {"spineColor", migrated->recipes.cover_spine_color}}},
      {"notes", notes},
      {"warnings", warnings},
      // The original file is only read; the caller saves a new schemaVersioned file.
      {"originalUntouched", true},
  };
}

Json CommandRouter::dispatch(const std::string& method, const Json& params) {
  try {
    if (method == "app.initialize") return app_initialize(params);
    if (method == "dialogs.selectDirectory" || method == "dialogs.selectFiles") {
      // With the host driving dialogs asynchronously, reaching this branch means the
      // caller bypassed begin_dialog. Refusing beats opening a modal dialog from inside
      // WebView2's message callback.
      if (defer_dialogs_) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInternalError,
                                    "该宿主必须通过异步文件选择完成 dialogs.*。"))}};
      }
      return method == "dialogs.selectDirectory" ? dialogs_select_directory(params)
                                                 : dialogs_select_files(params);
    }
    if (method == "grants.list") return grants_list(params);
    if (method == "shell.openDirectory") return shell_open_directory(params);
    if (method == "files.list") return files_list(params);
    if (method == "assets.scan") return assets_scan(params);
    if (method == "batch.preflight") return batch_preflight(params);
    if (method == "covers.preview") return covers_preview(params);
    if (method == "organize.scan") return organize_scan(params);
    if (method == "organize.plan") return organize_plan(params);
    if (method == "plans.buildImposition") return plans_build_imposition(params);
    if (method == "plans.buildCanvas") return plans_build_canvas(params);
    if (method == "previews.request") return previews_request(params);
    if (method == "previews.thumbnail") return previews_thumbnail(params);
    if (method == "jobs.start") return jobs_start(params);
    if (method == "jobs.get") return jobs_get(params);
    if (method == "jobs.cancel") return jobs_cancel(params);
    if (method == "jobs.list") return jobs_list(params);
    if (method == "outputs.preflight") return outputs_preflight(params);
    if (method == "outputs.recover") return outputs_recover(params);
    if (method == "projects.save") return projects_save(params);
    if (method == "projects.load") return projects_load(params);
    if (method == "settings.migrateLegacy") return settings_migrate_legacy(params);
  } catch (const std::exception& error) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInternalError,
                                std::string("处理请求时发生异常：") + error.what()))}};
  } catch (...) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInternalError, "处理请求时发生未知异常。"))}};
  }

  // An unknown method is a client bug; naming it beats a generic failure.
  return Json{{"__error", error_body(core::Error::make(
                              core::ErrorCode::kInvalidArgument,
                              "未知的方法：" + method))}};
}

Json CommandRouter::app_initialize(const Json& params) {
  (void)params;
  Json result;
  result["appVersion"] = kAppVersion;
  result["protocolVersion"] = protocol::kProtocolVersion;
  // Capability disclosure, including the PDF limitation the dependency imposes.
  result["capabilities"] = Json{
      {"imageFormats", Json::array({"png", "jpg", "jpeg", "bmp", "webp", "tif", "tiff", "gif"})},
      {"pdf", true},
      {"pdfJavascript", false},
      {"pdfXfa", false},
      {"methods", supported_methods()},
  };
  result["limits"] = Json{
      {"maxConcurrentJobs", 2},
      {"maxQueuedJobs", 32},
  };
  return result;
}

Json CommandRouter::dialogs_select_directory(const Json& params) {
  core::Error error;
  const std::string purpose = require_string(params, "purpose", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  if (purpose != "input" && purpose != "output") {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument,
                                "purpose 必须是 input 或 output。"))}};
  }

  // The picker is the host's, because only it owns the window and may block on a modal
  // dialog.  The page never names a path; it receives an opaque grant id.
  if (picker_) {
    const std::string chosen = picker_(purpose);
    if (chosen.empty()) {
      return Json{{"cancelled", true}, {"grants", Json::array()}};
    }
    const auto grant = add_grant(chosen, purpose);
    if (!grant.ok()) {
      return Json{{"__error", error_body(grant.error())}};
    }
    return Json{{"cancelled", false},
                {"grant", Json{{"grantId", grant->grant_id},
                               {"path", grant->utf8_path},
                               {"purpose", grant->purpose}}}};
  }

  // No picker wired (tests, or a headless host): report the grants that already exist so a
  // caller can still bind to one, but never invent a path.
  Json grants = Json::array();
  {
    std::lock_guard<std::mutex> lock(grants_mutex_);
    for (const auto& [id, grant] : grants_) {
      grants.push_back(
          Json{{"grantId", id}, {"path", grant.utf8_path}, {"purpose", grant.purpose}});
    }
  }
  return Json{{"cancelled", true}, {"grants", grants}};
}

// ---- deferred (non-reentrant) dialogs --------------------------------------
//
// See DeferredDialog in the header. The host calls begin_dialog() before answering
// WebView2's callback and finish_dialog() once the dialog has returned, so no modal loop
// ever runs inside WebMessageReceived.

namespace {

// Build the protocol envelope for a failure, reusing the caller's requestId.
std::string failure_envelope(const std::string& request_id, const core::Error& cause) {
  protocol::Response response;
  response.request_id = request_id;
  response.ok = false;
  protocol::ResponseError converted;
  converted.code = core::error_code_name(cause.code);
  converted.message = cause.message;
  converted.details = cause.details;
  converted.retryable = cause.retryable;
  response.error = std::move(converted);
  return protocol::to_json_string(response);
}

}  // namespace

DeferredDialog CommandRouter::begin_dialog(const std::string& request_json) {
  DeferredDialog dialog;
  const auto parsed = protocol::parse_request(request_json);
  if (!parsed.ok() || (parsed->method != "dialogs.selectDirectory" &&
                       parsed->method != "dialogs.selectFiles")) {
    // Not a dialog request: answer it normally and let the caller post the response.
    dialog.immediate_response = handle(request_json);
    return dialog;
  }
  dialog.request_id = parsed->request_id;

  if (parsed->method == "dialogs.selectDirectory") {
    core::Error error;
    dialog.purpose = require_string(parsed->params, "purpose", error);
    if (error.message.empty() && dialog.purpose != "input" && dialog.purpose != "output") {
      error = core::Error::make(core::ErrorCode::kInvalidArgument,
                                "purpose 必须是 input 或 output。");
    }
    if (!error.message.empty()) {
      dialog.immediate_response = failure_envelope(dialog.request_id, error);
      return dialog;
    }
    dialog.kind = DeferredDialog::Kind::kDirectory;
    return dialog;
  }

  // File dialog. The purpose picks the filter; save picks the dialog kind. An unknown
  // purpose is refused rather than silently opening "any file", because a page that asks
  // for something the host does not understand must not receive a file grant anyway.
  core::Error error;
  dialog.purpose = require_string(parsed->params, "purpose", error);
  static const std::vector<std::string> kFilePurposes = {"pdf", "image", "project", "any"};
  if (error.message.empty() &&
      std::find(kFilePurposes.begin(), kFilePurposes.end(), dialog.purpose) ==
          kFilePurposes.end()) {
    error = core::Error::make(core::ErrorCode::kInvalidArgument,
                              "purpose 必须是 pdf／image／project／any。");
  }
  if (!error.message.empty()) {
    dialog.immediate_response = failure_envelope(dialog.request_id, error);
    return dialog;
  }
  dialog.save = optional_bool(parsed->params, "save", false);
  dialog.kind = DeferredDialog::Kind::kFile;
  return dialog;
}

std::string CommandRouter::finish_dialog(const DeferredDialog& dialog,
                                         const std::string& chosen_path) {
  if (chosen_path.empty()) {
    // Cancelling is a normal outcome, not an error: the page keeps whatever it had.
    return protocol::to_json_string(
        protocol::make_success(dialog.request_id,
                               Json{{"cancelled", true}, {"grants", Json::array()}}));
  }

  if (dialog.kind == DeferredDialog::Kind::kDirectory) {
    const auto grant = add_grant(chosen_path, dialog.purpose);
    if (!grant.ok()) {
      return failure_envelope(dialog.request_id, grant.error());
    }
    return protocol::to_json_string(protocol::make_success(
        dialog.request_id,
        Json{{"cancelled", false},
             {"grant", Json{{"grantId", grant->grant_id},
                            {"path", grant->utf8_path},
                            {"purpose", grant->purpose}}}}));
  }

  // A save dialog may name a file that does not exist yet, so it cannot go through
  // add_file_grant (which requires an existing file). It returns the path directly: the
  // page asked to create it, and the job that consumes it re-validates the parent.
  if (dialog.save) {
    const auto absolute = adapters::win32::absolute_path(chosen_path, true);
    if (!absolute.ok()) {
      return failure_envelope(dialog.request_id, absolute.error());
    }
    return protocol::to_json_string(protocol::make_success(
        dialog.request_id,
        Json{{"cancelled", false},
             {"filePath", *absolute},
             {"purpose", dialog.purpose},
             {"created", false}}));
  }

  const auto grant = add_file_grant(chosen_path, dialog.purpose);
  if (!grant.ok()) {
    return failure_envelope(dialog.request_id, grant.error());
  }
  return protocol::to_json_string(protocol::make_success(
      dialog.request_id,
      Json{{"cancelled", false},
           {"file", Json{{"fileId", grant->file_id},
                         {"path", grant->utf8_path},
                         {"purpose", grant->purpose}}}}));
}

Json CommandRouter::dialogs_select_files(const Json& params) {
  core::Error error;
  const std::string purpose = require_string(params, "purpose", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  static const std::vector<std::string> kPurposes = {"pdf", "image", "project", "any"};
  if (std::find(kPurposes.begin(), kPurposes.end(), purpose) == kPurposes.end()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument,
                                "purpose 必须是 pdf／image／project／any。"))}};
  }
  const bool save = optional_bool(params, "save", false);

  if (!file_picker_) {
    // No picker (tests or headless): report the files already granted, never invent one.
    Json files = Json::array();
    {
      std::lock_guard<std::mutex> lock(files_mutex_);
      for (const auto& [id, grant] : files_) {
        files.push_back(Json{{"fileId", id}, {"path", grant.utf8_path},
                             {"purpose", grant.purpose}});
      }
    }
    return Json{{"cancelled", true}, {"files", files}};
  }

  const std::string chosen = file_picker_(purpose, save);
  if (chosen.empty()) {
    return Json{{"cancelled", true}, {"files", Json::array()}};
  }
  if (save) {
    const auto absolute = adapters::win32::absolute_path(chosen, true);
    if (!absolute.ok()) {
      return Json{{"__error", error_body(absolute.error())}};
    }
    return Json{{"cancelled", false}, {"filePath", *absolute}, {"purpose", purpose}};
  }
  const auto grant = add_file_grant(chosen, purpose);
  if (!grant.ok()) {
    return Json{{"__error", error_body(grant.error())}};
  }
  return Json{{"cancelled", false},
              {"file", Json{{"fileId", grant->file_id},
                            {"path", grant->utf8_path},
                            {"purpose", grant->purpose}}}};
}

Json CommandRouter::files_list(const Json& params) {
  (void)params;
  Json files = Json::array();
  {
    std::lock_guard<std::mutex> lock(files_mutex_);
    for (const auto& [id, grant] : files_) {
      files.push_back(
          Json{{"fileId", id}, {"path", grant.utf8_path}, {"purpose", grant.purpose}});
    }
  }
  return Json{{"files", files}, {"count", files.size()}};
}

Json CommandRouter::grants_list(const Json& params) {
  // Pure read: never opens a dialog, never invents a path.  The page uses this to bind to
  // a grant the user already chose, whereas dialogs.selectDirectory is the "ask the user
  // for a new one" action.  Keeping them separate matters because with a picker installed
  // selectDirectory is modal, so using it to enumerate popped a folder dialog from a
  // button labelled "load the authorised directory".
  (void)params;
  Json grants = Json::array();
  {
    std::lock_guard<std::mutex> lock(grants_mutex_);
    for (const auto& [id, grant] : grants_) {
      grants.push_back(
          Json{{"grantId", id}, {"path", grant.utf8_path}, {"purpose", grant.purpose}});
    }
  }
  return Json{{"grants", grants}, {"count", grants.size()}};
}

Json CommandRouter::shell_open_directory(const Json& params) {
  core::Error error;
  const std::string grant_id = require_string(params, "directoryGrantId", error);
  if (error.has_value()) return Json{{"__error", error_body(error)}};
  const auto path = resolve_grant(grant_id);
  if (!path.ok()) return Json{{"__error", error_body(path.error())}};
  if (!adapters::win32::is_directory(*path) || !directory_opener_ || !directory_opener_(*path)) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kAssetMissing, "无法打开此文件夹。", *path))}};
  }
  return Json{{"opened", true}};
}

Json CommandRouter::assets_scan(const Json& params) {
  core::Error error;
  const std::string grant_id = require_string(params, "directoryGrantId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto path = resolve_grant(grant_id);
  if (!path.ok()) {
    return Json{{"__error", error_body(path.error())}};
  }

  // Policy comes from the requesting workspace.
  core::ScanPolicy policy = core::ScanPolicy::kGeneralNatural;
  if (params.contains("workspace") && params["workspace"].is_string()) {
    const std::string workspace = params["workspace"].get<std::string>();
    if (workspace == "select") {
      policy = core::ScanPolicy::kImageSelector;
    } else if (workspace == "sort" && params.value("filesystemOrder", false)) {
      policy = core::ScanPolicy::kGeneralFilesystemOrder;
    }
  }

  ScanRequest request;
  request.utf8_folder = *path;
  request.policy = policy;
  request.probe_dimensions = params.value("probeDimensions", false);
  bool raw_split = params.value("workspace", std::string{}) == "split" &&
                   !optional_bool(params, "applyExif", true);
  request.probe = [](void* context, const std::string& file) {
    return probe_split_dimensions(file, *static_cast<const bool*>(context));
  };
  request.probe_context = &raw_split;

  const auto outcome = scan_folder(request);
  if (!outcome.ok()) {
    return Json{{"__error", error_body(outcome.error())}};
  }

  Json assets = Json::array();
  for (const ScannedAsset& asset : outcome->assets) {
    assets.push_back(Json{
        {"path", asset.full_path},
        {"name", asset.display_name},
        {"width", asset.width},
        {"height", asset.height},
        {"landscape", asset.is_landscape},
        {"sizeBytes", asset.size_bytes},
        {"modifiedTicks", asset.modified_ticks},
        {"createdTicks", asset.created_ticks},
    });
  }
  Json skipped = Json::array();
  for (const std::string& item : outcome->skipped) {
    skipped.push_back(item);
  }
  return Json{{"assets", assets}, {"skipped", skipped},
              {"policy", core::scan_policy_name(policy)}};
}

Json CommandRouter::plans_build_imposition(const Json& params) {
  const auto settings = collage_params(params);
  const auto recipe = recipe_from_params(settings);
  if (!recipe.ok()) {
    return Json{{"__error", error_body(recipe.error())}};
  }

  const auto options = imposition_options_from_params(settings);
  if (!options.ok()) {
    return Json{{"__error", error_body(options.error())}};
  }

  // Asset paths must be validated: the page names assets from a scan it already received,
  // but this handler re-checks that each file still exists before planning.
  if (!params.contains("assets") || !params["assets"].is_array()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument, "缺少 assets 数组。"))}};
  }
  std::vector<std::string> asset_ids;
  std::vector<ImageSourceStamp> stamps;
  for (const Json& item : params["assets"]) {
    if (!item.is_string()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "assets 必须是字符串数组。"))}};
    }
    const auto absolute = adapters::win32::absolute_path(item.get<std::string>(), false);
    if (!absolute.ok()) {
      return Json{{"__error", error_body(absolute.error())}};
    }
    const std::string& path = *absolute;
    const auto stamp = capture_image_stamp(path);
    if (!stamp.ok()) {
      return Json{{"__error", error_body(stamp.error())}};
    }
    stamps.push_back(*stamp);
    asset_ids.push_back(path);
  }
  if (asset_ids.empty()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument, "没有可排版的图片。"))}};
  }

  const auto imposition = core::build_imposition(asset_ids, *recipe, *options);
  if (!imposition.ok()) {
    return Json{{"__error", error_body(imposition.error())}};
  }

  // Cache the plan so plans.buildCanvas / previews.request can reference it by id without
  // the page resending the whole asset list.
  //
  // The id is unique per build, never derived from the content. Deriving it from
  // (canvasCount, assetCount) meant two different recipes over the same inputs produced the
  // SAME id, so an export could silently consume a plan the user never previewed -- exactly
  // the guarantee 01 §5 asks for ("导出参数使用不可变快照").
  std::string plan_id;
  const std::int32_t plan_version = 1;
  {
    std::lock_guard<std::mutex> lock(plan_mutex_);
    plan_id = "plan-" + std::to_string(++next_plan_);
    PlanCache cache;
    cache.imposition = *imposition;
    cache.recipe = *recipe;
    cache.asset_paths = asset_ids;
    cache.source_stamps = std::move(stamps);
    cache.plan_version = plan_version;
    plans_[plan_id] = std::move(cache);
    // Bound the plan cache: a user dragging a parameter slider builds plans continuously,
    // and an unbounded map of full impositions is a memory leak with extra steps.
    constexpr std::size_t kMaxPlans = 32;
    if (next_plan_ > kMaxPlans) {
      plans_.erase("plan-" + std::to_string(next_plan_ - kMaxPlans));
    }
  }

  Json summary = print_plan_json(*imposition, *recipe, asset_ids.size());
  summary["planId"] = plan_id;
  summary["planVersion"] = plan_version;
  summary["serialMapping"] =
      core::build_serial_mapping(asset_ids, *imposition, recipe->orientation).to_json();
  if (optional_bool(settings, "compareVersions", false)) {
    summary["versionComparison"] = compare_print_versions(asset_ids, *imposition, *recipe, *options);
  }
  return summary;
}

Json CommandRouter::plans_build_canvas(const Json& params) {
  core::Error error;
  const std::string plan_id = require_string(params, "planId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto page_index = optional_int(params, "canvasIndex", -1);
  if (page_index < 0) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument, "缺少 canvasIndex。"))}};
  }

  PlanCache cache;
  {
    std::lock_guard<std::mutex> lock(plan_mutex_);
    const auto found = plans_.find(plan_id);
    if (found == plans_.end()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kStaleVersion, "计划已失效，请重新生成。"))}};
    }
    cache = found->second;
  }
  if (static_cast<std::size_t>(page_index) >= cache.imposition.canvases.size()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument, "画布索引超出范围。"))}};
  }

  // Probe dimensions so the planner can compute crops.
  adapters::WicImageDecoder decoder;
  std::vector<core::AssetSize> sizes;
  const core::CanvasEntry& canvas = cache.imposition.canvases[page_index];
  for (const core::LogicalPage& page : canvas.pages) {
    if (page.is_blank()) {
      continue;
    }
    const auto source_index = static_cast<std::size_t>(page.options.source_index - 1);
    const auto checked = verify_image_stamp(page.asset_id, cache.source_stamps.at(source_index));
    if (!checked.ok()) {
      return Json{{"__error", error_body(checked.error())}};
    }
    const auto info = decoder.probe(page.asset_id);
    if (!info.ok()) {
      return Json{{"__error", error_body(info.error())}};
    }
    core::AssetSize size;
    size.asset_id = page.asset_id;
    size.width = info->width;
    size.height = info->height;
    sizes.push_back(size);
  }

  const auto layout = core::plan_canvas(canvas, cache.recipe, sizes);
  if (!layout.ok()) {
    return Json{{"__error", error_body(layout.error())}};
  }

  Json placements = Json::array();
  for (const core::Placement& placement : layout->placements) {
    placements.push_back(Json{
        {"assetPath", placement.asset_id},
        {"slot", placement.slot},
        {"logicalIndex", placement.logical_index},
        {"special", placement.special},
        {"fit", core::page_fit_name(placement.page_fit)},
        {"sourceBox", Json{{"x", placement.source_box.x},
                           {"y", placement.source_box.y},
                           {"width", placement.source_box.width},
                           {"height", placement.source_box.height}}},
        {"destination", Json{{"x", placement.destination.x},
                             {"y", placement.destination.y},
                             {"width", placement.destination.width},
                             {"height", placement.destination.height}}},
    });
  }
  Json texts = Json::array();
  for (const core::TextCommand& text : layout->texts) {
    texts.push_back(Json{{"text", text.text}, {"x", text.x}, {"y", text.y},
                         {"fontSize", text.font_size_px}});
  }
  return Json{
      {"canvasWidth", layout->canvas_width},
      {"canvasHeight", layout->canvas_height},
      {"marginPx", layout->margin_px},
      {"spacingPx", layout->spacing_px},
      {"fontSizePx", layout->font_size_px},
      {"placements", std::move(placements)},
      {"texts", std::move(texts)},
  };
}

Json CommandRouter::organize_scan(const Json& params) {
  core::Error error;
  const std::string grant_id = require_string(params, "rootGrantId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto root = resolve_grant(grant_id);
  if (!root.ok()) {
    return Json{{"__error", error_body(root.error())}};
  }
  const auto candidates = scan_organize_candidates(*root);
  if (!candidates.ok()) {
    return Json{{"__error", error_body(candidates.error())}};
  }
  Json list = Json::array();
  for (const OrganizeCandidate& candidate : *candidates) {
    list.push_back(Json{{"candidateId", candidate.candidate_id},
                        {"name", candidate.display_name},
                        {"path", candidate.utf8_path},
                        {"fileCount", candidate.file_count},
                        {"directoryCount", candidate.directory_count},
                        {"totalBytes", candidate.total_bytes}});
  }
  // The list is produced by the host from a grant the user chose. The page never assembles
  // a candidate path out of a name it typed -- that was the defect in the first version of
  // this workspace, where a textarea fed the request.
  return Json{{"root", *root}, {"rootGrantId", grant_id}, {"candidates", std::move(list)}};
}

Json CommandRouter::organize_plan(const Json& params) {
  core::Error error;
  const std::string target_grant = require_string(params, "outputGrantId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto target = resolve_grant(target_grant);
  if (!target.ok()) {
    return Json{{"__error", error_body(target.error())}};
  }

  OrganizeRequest request;
  request.utf8_target_dir = *target;
  request.backup_existing = optional_bool(params, "backupExisting", false);
  if (params.contains("quarantineGrantId") && params["quarantineGrantId"].is_string()) {
    const auto quarantine = resolve_grant(params["quarantineGrantId"].get<std::string>());
    if (!quarantine.ok()) {
      return Json{{"__error", error_body(quarantine.error())}};
    }
    request.utf8_quarantine_dir = *quarantine;
  }
  if (!params.contains("items") || !params["items"].is_array()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument, "缺少 items。"))}};
  }
  for (const Json& item : params["items"]) {
    if (!item.is_object() || !item.contains("path") || !item["path"].is_string()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument,
                                  "items 每项必须包含 path。"))}};
    }
    OrganizeItem entry;
    entry.utf8_path = item["path"].get<std::string>();
    entry.action = item.value("keep", false) ? OrganizeAction::kKeep : OrganizeAction::kIsolate;
    request.items.push_back(std::move(entry));
  }

  const auto plan = plan_organize(request, true);
  if (!plan.ok()) {
    return Json{{"__error", error_body(plan.error())}};
  }

  // Record the plan the user is being shown. The id is what execution must name; nothing
  // about the request is trusted afterwards except to prove it still matches.
  std::string plan_id;
  std::int32_t plan_version = 1;
  if (plan->kept + plan->isolated > 0) {
    std::lock_guard<std::mutex> lock(organize_mutex_);
    OrganizePlanCache cache;
    cache.request = request;
    cache.summary = *plan;
    cache.version = 1;
    plan_id = "org-" + std::to_string(++next_organize_);
    plan_version = cache.version;
    // Keep the table small: a working session previews a handful of times, and an entry is
    // only useful until it is executed or replaced.
    if (organize_plans_.size() > 8) {
      organize_plans_.erase(organize_plans_.begin());
    }
    organize_plans_[plan_id] = std::move(cache);
  }

  Json operations = Json::array();
  for (const OrganizeOperation& operation : plan->operations) {
    operations.push_back(Json{{"source", operation.source},
                              {"destination", operation.destination},
                              {"action", operation.action},
                              {"state", organize_state_name(operation.state)},
                              {"backupPath", operation.backup_path},
                              {"reason", operation.error},
                              {"fingerprint", operation.source_fingerprint}});
  }
  Json warnings = Json::array();
  for (const std::string& warning : plan->warnings) {
    warnings.push_back(warning);
  }
  Json response{{"operations", std::move(operations)},
              {"kept", plan->kept},
              {"isolated", plan->isolated},
              {"skipped", plan->skipped},
              {"warnings", std::move(warnings)},
              {"targetPath", request.utf8_target_dir},
              {"quarantinePath", request.utf8_quarantine_dir},
              {"backupExisting", request.backup_existing},
              {"executable", !plan_id.empty()}};
  if (!plan_id.empty()) {
    response["planId"] = plan_id;
    response["planVersion"] = plan_version;
  }
  return response;
}

Json CommandRouter::batch_preflight(const Json& params) {
  // Read-only. The batch page needs three facts it cannot compute itself:
  //   * which directories are BOOKS -- defined by containing 原文件, not by "has images"
  //     or "is a directory", which is why a plain one-level image scan got it wrong;
  //   * whether the step chain is legal under the native type contracts, and if not,
  //     which step is at fault;
  //   * what each step actually writes, so the UI stops predicting "generic two-digit
  //     directory" for the terminal stage.
  core::Error error;
  const std::string grant_id = require_string(params, "rootGrantId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto root = resolve_grant(grant_id);
  if (!root.ok()) {
    return Json{{"__error", error_body(root.error())}};
  }

  std::vector<PipelineStep> steps;
  if (params.contains("steps") && params["steps"].is_array()) {
    for (const Json& item : params["steps"]) {
      if (!item.is_object() || !item.contains("operation") ||
          !item["operation"].is_string()) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInvalidArgument,
                                    "steps 每项必须包含 operation。"))}};
      }
      BatchOperation parsed;
      const std::string id = item["operation"].get<std::string>();
      if (!parse_batch_operation(id, parsed)) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInvalidArgument,
                                    "未知的批处理步骤：" + id))}};
      }
      PipelineStep step;
      step.operation = parsed;
      step.keep_output = item.value("keep", false);
      steps.push_back(step);
    }
  }

  const auto pipeline = pipeline_options_from_params(params);
  if (!pipeline.ok()) {
    return Json{{"__error", error_body(pipeline.error())}};
  }
  const auto books = preflight_books(*root, steps, *pipeline);
  if (!books.ok()) {
    return Json{{"__error", error_body(books.error())}};
  }

  Json book_list = Json::array();
  Json skipped = Json::array();
  for (const BookPreflight& book : *books) {
    const std::string name = adapters::win32::file_name(book.path);
    Json report{{"name", name}, {"path", book.path}, {"imageCount", book.image_count},
                {"printStatus", "not_requested"}, {"printStages", Json::array()}};
    for (const PrintStageCheck& check : book.print_stages) {
      Json stage{{"stepIndex", check.step_index}, {"printStatus", "deferred"}};
      if (check.error.code != core::ErrorCode::kNone) {
        stage["printStatus"] = "blocked";
        stage["printError"] = error_body(check.error);
      } else if (check.plan.has_value()) {
        stage["printStatus"] = check.plan->warnings.empty() ? "ready" : "warning";
        stage["printPlan"] = print_plan_json(*check.plan, pipeline->collage, check.source_count);
      }

      // Show the first print plan by default and promote a later failure to book status.
      if (report["printStatus"] == "not_requested" || stage["printStatus"] == "blocked") {
        report["printStatus"] = stage["printStatus"];
      }
      if (stage.contains("printPlan") && !report.contains("printPlan")) {
        report["printPlan"] = stage["printPlan"];
      }
      if (stage.contains("printError") && !report.contains("printError")) {
        report["printError"] = stage["printError"];
      }
      report["printStages"].push_back(std::move(stage));
    }
    if (book.image_count == 0) {
      skipped.push_back(name);
    }
    book_list.push_back(std::move(report));
  }

  // Step contracts: what each step accepts, produces, and where its artefacts land.
  Json step_list = Json::array();
  for (std::size_t index = 0; index < steps.size(); ++index) {
    const StepContract& contract = step_contract(steps[index].operation);
    Json accepts = Json::array();
    for (ArtifactType type : contract.accepts) {
      accepts.push_back(artifact_type_name(type));
    }
    char ordinal[8];
    std::snprintf(ordinal, sizeof(ordinal), "%02zu", index);
    // The terminal step does not write a numbered folder: it sorts the two-digit step
    // outputs into 整理结果 / 隔离项. Predicting "%02zu" for it was the visible defect.
    Json outputs = Json::array();
    if (contract.terminal) {
      outputs.push_back("整理结果");
      outputs.push_back("隔离项");
    } else {
      outputs.push_back(std::string(ordinal));
    }
    step_list.push_back(Json{{"index", static_cast<std::int64_t>(index)},
                             {"operation", batch_operation_id(steps[index].operation)},
                             {"label", batch_operation_label(steps[index].operation)},
                             {"accepts", std::move(accepts)},
                             {"produces", artifact_type_name(pipeline_output_type(
                                 steps[index].operation, pipeline->collage.print_order))},
                             {"terminal", contract.terminal},
                             {"keepsOutput", steps[index].keep_output},
                             {"outputs", std::move(outputs)}});
  }

  Json problems = Json::array();
  bool ok_chain = true;
  if (!steps.empty()) {
    const auto validation = validate_pipeline(steps, pipeline->collage.print_order);
    ok_chain = validation.ok;
    for (const std::string& problem : validation.problems) {
      problems.push_back(problem);
    }
  } else {
    ok_chain = false;
    problems.push_back("没有配置任何批处理步骤。");
  }

  // Read the counts BEFORE moving the arrays into the response: braced-initialiser order is
  // left to right, so a later `book_list.size()` would run on a moved-from vector and report
  // zero books next to a non-empty list.
  const auto book_count = static_cast<std::int64_t>(book_list.size());
  const auto step_count = static_cast<std::int64_t>(step_list.size());

  return Json{{"root", *root},
              {"books", std::move(book_list)},
              {"bookCount", book_count},
              {"booksWithoutImages", std::move(skipped)},
              {"steps", std::move(step_list)},
              {"stepCount", step_count},
              {"pipelineValid", ok_chain},
              {"problems", std::move(problems)},
              {"batchCompatibleDefault", false}};
}

core::Result<core::CoverSettings> CommandRouter::cover_settings_from_params(const Json& params) {
  // One place for the cover parameter mapping: the preview and the three exports must
  // describe the same cover, so a renamed or reordered field cannot diverge between them.
  core::CoverSettings settings;
  settings.canvas_paper = params.value("canvasPaper", std::string("A4"));
  settings.book_paper = params.value("bookPaper", std::string("A4"));
  settings.book_landscape = optional_bool(params, "bookLandscape", true);
  settings.show_flap = optional_bool(params, "showFlap", true);
  settings.spine_width_mm = params.value("spineWidthMm", 10.0);
  settings.dpi = optional_int(params, "dpi", 300);
  settings.mode = optional_bool(params, "puzzleMode", false) ? core::CoverMode::kPuzzle
                                                            : core::CoverMode::kNormal;
  settings.double_export = optional_bool(params, "doubleExport", false);
  // Crop marks are painted into the EXPORTED canvas only. A preview must never show them as
  // if they were part of the artwork, so this is forced off in covers.preview.
  settings.crop_marks = optional_bool(params, "cropMarks", false);
  settings.hide_horizontal_crop_marks = optional_bool(params, "hideHorizontalCropMarks", false);
  settings.spine_color = params.value("spineColor", std::string("#cccccc"));
  if (settings.dpi < 36 || settings.dpi > 2400) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "封面 DPI 超出支持范围。",
                             std::to_string(settings.dpi));
  }
  if (settings.spine_width_mm < 0.0 || settings.spine_width_mm > 200.0) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "书脊宽度超出支持范围。",
                             std::to_string(settings.spine_width_mm));
  }
  return settings;
}

namespace {

constexpr std::pair<core::CoverRegion, const char*> kCoverWireRegions[] = {
    {core::CoverRegion::kLeftFlap, "leftFlap"},
    {core::CoverRegion::kLeftCover, "leftCover"},
    {core::CoverRegion::kSpine, "spine"},
    {core::CoverRegion::kRightCover, "rightCover"},
    {core::CoverRegion::kRightFlap, "rightFlap"},
};

}  // namespace

core::Result<std::vector<CoverInputImage>> CommandRouter::cover_images_from_params(
    const Json& params) const {
  std::vector<CoverInputImage> images;
  if (!params.contains("images") || !params["images"].is_object()) {
    return images;
  }
  for (const auto& [region, key] : kCoverWireRegions) {
    if (!params["images"].contains(key)) {
      continue;
    }
    const Json& value = params["images"][key];
    if (!value.is_string() || value.get<std::string>().empty()) {
      continue;
    }
    const std::string raw = value.get<std::string>();
    // Each region image is either a file id from a native dialog or a path already covered
    // by an authorised grant. A cover region cannot name an arbitrary path: that would let
    // the page read any image on the machine through the export or the preview.
    std::string resolved_path;
    bool authorised = false;
    if (raw.rfind("file-", 0) == 0) {
      const auto resolved = resolve_file_grant(raw);
      if (!resolved.ok()) {
        return resolved.error();
      }
      resolved_path = *resolved;
      authorised = true;
    } else {
      const auto absolute = adapters::win32::absolute_path(raw, false);
      if (!absolute.ok()) {
        return absolute.error();
      }
      resolved_path = *absolute;
      std::lock_guard<std::mutex> lock(grants_mutex_);
      for (const auto& [id, grant] : grants_) {
        const auto under = adapters::win32::is_same_or_under(resolved_path, grant.utf8_path);
        if (under.ok() && *under) {
          authorised = true;
          break;
        }
      }
    }
    if (!authorised) {
      return core::Error::make(core::ErrorCode::kPermissionDenied,
                               "封面区域图片不在已授权范围内，请使用「选择图片」。", raw);
    }
    CoverInputImage input;
    input.region = region;
    input.utf8_path = resolved_path;
    images.push_back(std::move(input));
  }
  return images;
}

Json CommandRouter::covers_preview(const Json& params) {
  const auto settings = cover_settings_from_params(params);
  if (!settings.ok()) {
    return Json{{"__error", error_body(settings.error())}};
  }
  const auto images = cover_images_from_params(params);
  if (!images.ok()) {
    return Json{{"__error", error_body(images.error())}};
  }

  // The preview is explicitly NOT the exported canvas: crop marks belong to the artifact,
  // and a preview that painted them would make the two look identical when they are not.
  core::CoverSettings show = *settings;
  show.crop_marks = false;
  show.show_guides = optional_bool(params, "showGuides", false);

  const std::string which = params.value("view", std::string("unfold"));
  const CoverOutput output = which == "canvas" ? CoverOutput::kCanvas : CoverOutput::kUnfold;
  const std::int32_t long_edge = optional_int(params, "maxLongEdge", 1200);

  const auto rendered = render_cover_preview(show, *images, output, long_edge,
                                             optional_int(params, "pageIndex", 0));
  if (!rendered.ok()) {
    return Json{{"__error", error_body(rendered.error())}};
  }

  // Images travel as URLs, exactly like collage previews and thumbnails (02 §5): a cover
  // unfold at 300 DPI is tens of megabytes of PNG, and base64 inside JSON would be both
  // slower and, above the 32 MiB message limit, impossible.
  const std::string preview_id = previews_.put(rendered->png, "image/png");
  if (preview_id.empty()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kMemoryLimit,
                                "封面预览超出缓存单条上限。"))}};
  }
  const core::CoverPixelGeometry& g = rendered->geometry;
  const auto rect_json = [](const core::PixelRect& rect) {
    return Json{{"x", rect.x}, {"y", rect.y}, {"width", rect.width}, {"height", rect.height}};
  };
  Json regions = Json::array();
  for (const auto& [region, rect] : rendered->unfold_regions) {
    auto entry = rect_json(rect);
    for (const auto& [wire_region, key] : kCoverWireRegions) {
      if (wire_region == region) {
        entry["region"] = key;
        break;
      }
    }
    regions.push_back(std::move(entry));
  }
  Json windows = Json::array();
  for (const auto& page : rendered->unfold_windows) {
    Json page_windows = Json::array();
    for (const auto& rect : page) page_windows.push_back(rect_json(rect));
    windows.push_back(std::move(page_windows));
  }
  return Json{
      {"previewUrl", PreviewStore::url_for(preview_id)},
      {"previewId", preview_id},
      {"width", rendered->width},
      {"height", rendered->height},
      {"scale", rendered->scale},
      {"unfoldExceedsCanvas", rendered->unfold_exceeds_canvas},
      {"pageCount", rendered->page_count},
      {"unfoldLayout", Json{{"width", rendered->unfold_width}, {"height", rendered->unfold_height},
                            {"regions", std::move(regions)}, {"pageWindows", std::move(windows)}}},
      {"cropMarksInPreview", false},
      {"geometry",
       Json{{"coverWidthPx", g.cover_w_px},
            {"flapWidthPx", g.flap_w_px},
            {"spineWidthPx", g.spine_w_px},
            {"totalWidthPx", g.total_w_px},
            {"totalHeightPx", g.total_h_px},
            {"canvasWidthPx", g.canvas_w_px},
            {"canvasHeightPx", g.canvas_h_px},
            {"coverWidthMm", g.cover_w_mm},
            {"flapWidthMm", g.flap_w_mm},
            {"spineWidthMm", g.spine_w_mm},
            {"totalWidthMm", g.total_w_mm},
            {"totalHeightMm", g.total_h_mm},
            {"canvasWidthMm", g.canvas_w_mm},
            {"canvasHeightMm", g.canvas_h_mm}}},
      {"sizesText", core::cover_sizes_text(g)},
  };
}

Json CommandRouter::previews_thumbnail(const Json& params) {
  // A thumbnail decodes one source image at a small size and hands back a URL.
  //
  // This is the same "URL, not Base64" rule as previews.request (02 §5). Before it existed
  // the asset workspaces could only show a file name, which is why the sort and select
  // screens had no real thumbnails: the data to draw one was never produced.
  //
  // The asset must already be an authorised file grant, so the page cannot use this to look
  // at an arbitrary path.
  core::Error error;
  const std::string asset_id = require_string(params, "assetId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto target_long_edge = optional_int(params, "targetLongEdge", 220);
  if (target_long_edge < 16 || target_long_edge > 2048) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument,
                                "targetLongEdge 必须在 16 与 2048 之间。"))}};
  }

  // Two accepted forms: a scan path that is under an authorised directory, or a file grant.
  // Anything else is refused, which is what keeps the thumbnail path from becoming an
  // arbitrary image reader.
  std::string path;
  if (params.contains("fileId") && params["fileId"].is_string()) {
    const auto resolved = resolve_file_grant(params["fileId"].get<std::string>());
    if (!resolved.ok()) {
      return Json{{"__error", error_body(resolved.error())}};
    }
    path = *resolved;
  } else {
    bool authorised = false;
    {
      std::lock_guard<std::mutex> lock(grants_mutex_);
      for (const auto& [id, grant] : grants_) {
        if (grant.purpose != "input" && grant.purpose != "output") {
          continue;
        }
        const auto under = adapters::win32::is_same_or_under(asset_id, grant.utf8_path);
        if (under.ok() && *under) {
          authorised = true;
          break;
        }
      }
    }
    if (!authorised) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kPermissionDenied,
                                  "缩略图请求的图片不在已授权目录内。", asset_id))}};
    }
    path = asset_id;
  }

  if (!adapters::win32::is_file(path)) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kAssetMissing, "图片已不存在。", path))}};
  }
  adapters::WicImageDecoder decoder;
  ports::DecodeOptions options;
  options.apply_exif = optional_bool(params, "applyExif", true);
  options.max_dimension = target_long_edge;
  const auto image = decoder.decode(path, options);
  if (!image.ok()) {
    return Json{{"__error", error_body(image.error())}};
  }
  ports::EncodeOptions encode;
  encode.format = ports::ImageFormat::kPng;
  const auto png = ports::encode_image(*image, encode);
  if (!png.ok()) {
    return Json{{"__error", error_body(png.error())}};
  }
  const std::string thumbnail_id = previews_.put(*png, "image/png");
  if (thumbnail_id.empty()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kMemoryLimit,
                                "缩略图超出缓存单条上限。"))}};
  }
  return Json{{"thumbnailUrl", PreviewStore::url_for(thumbnail_id)},
              {"thumbnailId", thumbnail_id},
              {"mimeType", "image/png"},
              {"width", image->width},
              {"height", image->height},
              {"assetId", asset_id}};
}

Json CommandRouter::previews_request(const Json& params) {
  // A preview renders at reduced resolution through the same plan, so what the user sees
  // and what gets exported share one geometry.
  core::Error error;
  const std::string plan_id = require_string(params, "planId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto page_index = optional_int(params, "canvasIndex", -1);
  if (page_index < 0) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument, "缺少 canvasIndex。"))}};
  }
  // Preview scale, expressed as a target long edge.  0 means full resolution.
  const auto target_long_edge = optional_int(params, "targetLongEdge", 1200);
  // The page echoes the plan version it is rendering. A mismatch means the answer would
  // describe a plan the user has already replaced, so it is refused rather than returned:
  // 03 §4 requires STALE_VERSION for exactly this case.
  const auto expected_version = optional_int(params, "planVersion", -1);

  PlanCache cache;
  {
    std::lock_guard<std::mutex> lock(plan_mutex_);
    const auto found = plans_.find(plan_id);
    if (found == plans_.end()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kStaleVersion, "计划已失效，请重新生成。"))}};
    }
    cache = found->second;
  }
  if (expected_version >= 0 && expected_version != cache.plan_version) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kStaleVersion,
                                "预览请求针对的是已过期的计划版本。",
                                "expected=" + std::to_string(expected_version) +
                                    "; current=" + std::to_string(cache.plan_version)))}};
  }
  if (static_cast<std::size_t>(page_index) >= cache.imposition.canvases.size()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument, "画布索引超出范围。"))}};
  }

  adapters::WicImageDecoder decoder;
  std::vector<core::AssetSize> sizes;
  const core::CanvasEntry& canvas = cache.imposition.canvases[page_index];
  for (const core::LogicalPage& page : canvas.pages) {
    if (page.is_blank()) {
      continue;
    }
    const auto source_index = static_cast<std::size_t>(page.options.source_index - 1);
    const auto checked = verify_image_stamp(page.asset_id, cache.source_stamps.at(source_index));
    if (!checked.ok()) {
      return Json{{"__error", error_body(checked.error())}};
    }
    const auto info = decoder.probe(page.asset_id);
    if (!info.ok()) {
      return Json{{"__error", error_body(info.error())}};
    }
    core::AssetSize size;
    size.asset_id = page.asset_id;
    size.width = info->width;
    size.height = info->height;
    sizes.push_back(size);
  }

  // Full-resolution geometry first, then a proportional render size.
  const auto full = core::plan_canvas(canvas, cache.recipe, sizes);
  if (!full.ok()) {
    return Json{{"__error", error_body(full.error())}};
  }
  std::int32_t render_w = full->canvas_width;
  std::int32_t render_h = full->canvas_height;
  if (target_long_edge > 0 &&
      std::max(full->canvas_width, full->canvas_height) > target_long_edge) {
    const double ratio = static_cast<double>(target_long_edge) /
                         static_cast<double>(std::max(full->canvas_width, full->canvas_height));
    render_w = std::max<std::int32_t>(1, static_cast<std::int32_t>(full->canvas_width * ratio));
    render_h = std::max<std::int32_t>(1, static_cast<std::int32_t>(full->canvas_height * ratio));
  }

  const auto layout = core::plan_canvas(canvas, cache.recipe, sizes, render_w, render_h);
  if (!layout.ok()) {
    return Json{{"__error", error_body(layout.error())}};
  }

  adapters::D2DRenderer renderer;
  DecoderImageSource source(decoder);
  ports::FontRequest font;
  font.path = cache.recipe.font_path;
  font.size_px = layout->font_size_px;
  auto rendered = renderer.render_canvas(*layout, source, font);
  if (!rendered.ok()) {
    return Json{{"__error", error_body(rendered.error())}};
  }

  // Guides are a preview overlay: drawn here and only here.
  if (cache.recipe.show_guides) {
    (void)renderer.draw_guides(rendered->image, *layout);
  }

  ports::EncodeOptions encode;
  encode.format = ports::ImageFormat::kPng;
  encode.dpi = cache.recipe.dpi;
  const auto png = ports::encode_image(rendered->image, encode);
  if (!png.ok()) {
    return Json{{"__error", error_body(png.error())}};
  }

  Json warnings = Json::array();
  for (const ports::RenderWarning& warning : rendered->warnings) {
    warnings.push_back(Json{{"code", warning.code}, {"message", warning.message}});
  }

  // 02 §5: previews travel as URLs, not as Base64 inside JSON. The encoded PNG is handed to
  // a bounded store and the page receives an opaque id.
  //
  // Base64 in the message was not merely inelegant: a real comic page at 1200 px is hundreds
  // of kilobytes of PNG, base64 adds a third, and the message path has a 32 MiB ceiling. Ten
  // canvases of a real book would approach it, and every decoded copy would stay alive in
  // JS. As a URL the browser owns the pixels, can evict them, and the JSON stays small.
  const std::string preview_id = previews_.put(*png, "image/png");
  if (preview_id.empty()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kMemoryLimit,
                                "预览图超出缓存单条上限，无法以 URL 形式提供。",
                                "bytes=" + std::to_string(png->size())))}};
  }
  // planVersion and the echoed requestGeneration let the page drop an answer that belongs
  // to a plan or a click the user has already moved past. Without them a fast page-turn
  // could paint an older canvas over a newer one with no way to tell.
  Json result{{"previewUrl", PreviewStore::url_for(preview_id)},
              {"previewId", preview_id},
              {"mimeType", "image/png"},
              {"width", rendered->image.width},
              {"height", rendered->image.height},
              {"planId", plan_id},
              {"planVersion", cache.plan_version},
              {"canvasIndex", page_index},
              {"warnings", std::move(warnings)}};
  if (params.contains("requestGeneration") &&
      params["requestGeneration"].is_number_integer()) {
    result["requestGeneration"] = params["requestGeneration"].get<std::int64_t>();
  }
  return result;
}

bool CommandRouter::fetch_preview(const std::string& url_or_path,
                                  std::vector<std::uint8_t>& bytes,
                                  std::string& mime_type) {
  const std::string id = PreviewStore::id_from_path(url_or_path);
  if (id.empty()) {
    return false;
  }
  PreviewEntry entry;
  if (!previews_.get(id, entry)) {
    return false;
  }
  bytes = std::move(entry.bytes);
  mime_type = entry.mime_type;
  return true;
}

void CommandRouter::clear_previews() { previews_.clear(); }

Json CommandRouter::jobs_start(const Json& params) {
  core::Error error;
  const std::string operation = require_string(params, "operation", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  // Only the defined business operations are reachable.  This is a closed enum, not a
  // reflective dispatch.
  static const std::vector<std::string> kAllowed = {
      "exportOrder",  "exportSelection", "splitImages",   "exportCollage",
      "imagesToPdf",  "pdfToImages",     "exportCoverCanvas", "exportCoverUnfold",
      "exportCoverSizes", "organizeOutput", "runBatch",
  };
  if (std::find(kAllowed.begin(), kAllowed.end(), operation) == kAllowed.end()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument,
                                "不支持的任务类型：" + operation))}};
  }
  if (jobs_ == nullptr) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInternalError, "任务管理器不可用。"))}};
  }

  // The output directory is always an authorised grant, never a raw path from the page.
  std::string output_path;
  if (params.contains("outputGrantId") && params["outputGrantId"].is_string()) {
    const auto resolved = resolve_grant(params["outputGrantId"].get<std::string>());
    if (!resolved.ok()) {
      return Json{{"__error", error_body(resolved.error())}};
    }
    output_path = *resolved;
  }

  // Build the job body for the requested operation.  Anything not yet wired returns an
  // explicit error rather than a job id, so the UI never shows a phantom export.
  JobBody body;
  double estimated_memory_mb = 128.0;

  if (operation == "exportOrder") {
    if (output_path.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少输出目录授权。"))}};
    }
    if (!params.contains("orderedSources") || !params["orderedSources"].is_array()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少 orderedSources。"))}};
    }
    SortExportRequest request;
    request.utf8_output_dir = output_path;
    for (const Json& item : params["orderedSources"]) {
      if (!item.is_string()) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInvalidArgument,
                                    "orderedSources 必须是字符串数组。"))}};
      }
      request.ordered_sources.push_back(item.get<std::string>());
    }
    request.digits = optional_int(params, "digits", 3);
    request.start_number = optional_int(params, "startNumber", 1);
    request.separate_unselected = optional_bool(params, "separateUnselected", false);
    if (params.contains("unselectedSources") && params["unselectedSources"].is_array()) {
      for (const Json& item : params["unselectedSources"]) {
        if (item.is_string()) {
          request.unselected_sources.push_back(item.get<std::string>());
        }
      }
    }
    body = [request](JobProgress& progress, const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = export_sort(
          request,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      outcome.state = JobState::kSucceeded;
      outcome.produced_paths = summary->produced_names;
      return outcome;
    };
  } else if (operation == "exportSelection") {
    if (output_path.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少输出目录授权。"))}};
    }
    if (!params.contains("items") || !params["items"].is_array()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少 items。"))}};
    }
    SelectionExportRequest request;
    request.utf8_output_dir = output_path;
    for (const Json& item : params["items"]) {
      if (!item.is_object() || !item.contains("path")) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInvalidArgument,
                                    "items 每项必须包含 path。"))}};
      }
      SelectionItem entry;
      entry.full_path = item["path"].get<std::string>();
      entry.display_name = item.value("name", adapters::win32::file_name(entry.full_path));
      entry.is_landscape = item.value("landscape", false);
      entry.selected = item.value("selected", false);
      request.items.push_back(std::move(entry));
    }
    body = [request](JobProgress& progress, const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = export_selection(
          request,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      outcome.state = JobState::kSucceeded;
      outcome.produced_paths = summary->produced_names;
      return outcome;
    };
  } else if (operation == "splitImages") {
    if (output_path.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少输出目录授权。"))}};
    }
    if (!params.contains("items") || !params["items"].is_array()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少 items。"))}};
    }
    SplitExportRequest request;
    request.utf8_output_dir = output_path;
    if (params.value("direction", std::string("japanese")) == "chinese") {
      request.direction = SplitDirection::kChinese;
    }
    request.batch_compatible = optional_bool(params, "batchCompatible", false);
    for (const Json& item : params["items"]) {
      if (!item.is_object() || !item.contains("path")) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInvalidArgument,
                                    "items 每项必须包含 path。"))}};
      }
      SplitItem entry;
      entry.source_path = item["path"].get<std::string>();
      entry.width = item.value("width", 0);
      entry.height = item.value("height", 0);
      request.items.push_back(std::move(entry));
    }
    body = [request](JobProgress& progress, const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = export_split(
          request,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      outcome.state = JobState::kSucceeded;
      outcome.produced_paths = summary->produced_names;
      return outcome;
    };
  } else if (operation == "exportCollage") {
    if (output_path.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少输出目录授权。"))}};
    }
    // Preview and export must consume ONE immutable plan. Accepting a fresh recipe plus an
    // asset list meant "what you saw" and "what was written" were only assumed to agree:
    // the page could send a recipe it never previewed, and a parameter changed after the
    // last preview would silently produce a different file.
    //
    // The page names the plan it previewed. Export consumes that cached plan, and
    // a stale id or version is refused (03 §4 STALE_VERSION).
    core::Error plan_error;
    const std::string plan_id = require_string(params, "planId", plan_error);
    if (!plan_error.message.empty()) {
      return Json{{"__error", error_body(plan_error)}};
    }
    const auto expected_version = optional_int(params, "planVersion", -1);

    PlanCache cache;
    {
      std::lock_guard<std::mutex> lock(plan_mutex_);
      const auto found = plans_.find(plan_id);
      if (found == plans_.end()) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kStaleVersion,
                                    "导出所引用的计划已失效，请重新生成计划与预览。"))}};
      }
      cache = found->second;
      if (expected_version >= 0 && expected_version != cache.plan_version) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kStaleVersion,
                                    "导出所引用的计划版本已过期。",
                                    "expected=" + std::to_string(expected_version) +
                                        "; current=" + std::to_string(cache.plan_version)))}};
      }
    }

    CollageExportRequest request;
    request.utf8_output_dir = output_path;
    request.recipe = cache.recipe;
    request.imposition = std::move(cache.imposition);
    request.asset_paths = std::move(cache.asset_paths);
    request.source_stamps = std::move(cache.source_stamps);
    request.plan_id = plan_id;
    request.plan_version = cache.plan_version;
    // A full A4 canvas is ~35 MiB RGBA plus decoder and encoder buffers.
    estimated_memory_mb = 256.0;
    body = [request](JobProgress& progress, const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = export_collage(
          request,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      outcome.state = JobState::kSucceeded;
      outcome.produced_paths = summary->summary.produced_names;
      outcome.warnings = summary->summary.warnings;
      return outcome;
    };
  } else if (operation == "imagesToPdf") {
    // The output file must live inside a directory the user authorised. The page names it
    // either as `outputFile` (from the SAVE dialog) or as `fileName` relative to
    // `outputGrantId`. Accepting an arbitrary path here would make this an arbitrary
    // file-write primitive, which 03 §3 forbids.
    std::string output_file;
    core::Error path_error;
    if (params.contains("outputFile") && params["outputFile"].is_string()) {
      output_file = params["outputFile"].get<std::string>();
      const auto absolute = adapters::win32::absolute_path(output_file, true);
      if (!absolute.ok()) {
        return Json{{"__error", error_body(absolute.error())}};
      }
      output_file = *absolute;
      // Authorised when the path is under the named grant, or under ANY output grant the
      // host issued (a save dialog the user already confirmed).
      bool authorised = false;
      if (params.contains("outputGrantId") && params["outputGrantId"].is_string()) {
        const auto parent_grant = resolve_grant(params["outputGrantId"].get<std::string>());
        if (!parent_grant.ok()) {
          return Json{{"__error", error_body(parent_grant.error())}};
        }
        const auto under = adapters::win32::is_same_or_under(output_file, *parent_grant);
        authorised = under.ok() && *under;
      }
      if (!authorised) {
        std::lock_guard<std::mutex> lock(grants_mutex_);
        for (const auto& [id, grant] : grants_) {
          if (grant.purpose != "output") {
            continue;
          }
          const auto under = adapters::win32::is_same_or_under(output_file, grant.utf8_path);
          if (under.ok() && *under) {
            authorised = true;
            break;
          }
        }
      }
      if (!authorised) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kUnsafePath,
                                    "PDF 输出路径不在已授权的输出目录内。", output_file))}};
      }
    } else if (output_path.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument,
                                  "缺少 PDF 输出文件或输出目录授权。"))}};
    } else {
      const std::string name = params.value("fileName", std::string("合并文档.pdf"));
      if (name.empty() || name.find_first_of("\\/:*?\"<>|") != std::string::npos ||
          name == "." || name == "..") {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInvalidArgument, "PDF 文件名无效。"))}};
      }
      output_file = adapters::win32::join_path(output_path, name);
    }
    (void)path_error;
    if (!params.contains("images") || !params["images"].is_array()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少 images。"))}};
    }
    ImagesToPdfRequest request;
    request.utf8_output_file = output_file;
    request.fallback_dpi = params.value("fallbackDpi", 72.0);
    request.merge_into_target = optional_bool(params, "mergeIntoTarget", false);
    for (const Json& item : params["images"]) {
      if (item.is_string()) {
        request.image_paths.push_back(item.get<std::string>());
      }
    }
    body = [request](JobProgress& progress, const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = export_images_to_pdf(
          request,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      outcome.state = JobState::kSucceeded;
      outcome.produced_paths = summary->produced_names;
      return outcome;
    };
  } else if (operation == "pdfToImages") {
    if (output_path.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少输出目录授权。"))}};
    }
    core::Error pdf_error;
    std::string pdf_path;
    if (params.contains("pdfFileId") && params["pdfFileId"].is_string()) {
      // The natural route: the user picked the PDF in a native dialog, so the page holds an
      // opaque id rather than a path it composed.
      const auto resolved = resolve_file_grant(params["pdfFileId"].get<std::string>());
      if (!resolved.ok()) {
        return Json{{"__error", error_body(resolved.error())}};
      }
      pdf_path = *resolved;
    } else {
      pdf_path = require_string(params, "pdfPath", pdf_error);
      if (!pdf_error.message.empty()) {
        return Json{{"__error", error_body(pdf_error)}};
      }
      // A bare path is only accepted when it is somewhere the user already authorised: an
      // input directory or a file grant. Otherwise this would be an arbitrary file reader.
      const auto absolute = adapters::win32::absolute_path(pdf_path, false);
      if (!absolute.ok()) {
        return Json{{"__error", error_body(absolute.error())}};
      }
      pdf_path = *absolute;
      bool authorised = false;
      {
        std::lock_guard<std::mutex> lock(grants_mutex_);
        for (const auto& [id, grant] : grants_) {
          const auto under = adapters::win32::is_same_or_under(pdf_path, grant.utf8_path);
          if (under.ok() && *under) {
            authorised = true;
            break;
          }
        }
      }
      if (!authorised) {
        std::lock_guard<std::mutex> file_lock(files_mutex_);
        for (const auto& [id, grant] : files_) {
          if (grant.utf8_path == pdf_path) {
            authorised = true;
            break;
          }
        }
      }
      if (!authorised) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kPermissionDenied,
                                    "PDF 不在已授权的目录内，请使用「选择 PDF」按钮。",
                                    pdf_path))}};
      }
    }
    if (!adapters::win32::is_file(pdf_path)) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kAssetMissing, "PDF 文件不存在。", pdf_path))}};
    }
    PdfToImagesRequest request;
    request.utf8_pdf_path = pdf_path;
    request.utf8_output_dir = output_path;
    request.dpi = optional_int(params, "dpi", 300);
    request.stem_prefixed = optional_bool(params, "stemPrefixed", false);
    request.merge_into_target = optional_bool(params, "mergeIntoTarget", false);
    body = [request](JobProgress& progress, const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = export_pdf_to_images(
          request,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      outcome.state = JobState::kSucceeded;
      outcome.produced_paths = summary->produced_names;
      return outcome;
    };
  } else if (operation == "exportCoverCanvas" || operation == "exportCoverUnfold" ||
             operation == "exportCoverSizes") {
    if (output_path.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少输出目录授权。"))}};
    }
    CoverExportRequest request;
    request.utf8_output_dir = output_path;
    request.output = operation == "exportCoverUnfold"
                         ? CoverOutput::kUnfold
                         : (operation == "exportCoverSizes" ? CoverOutput::kSizes
                                                            : CoverOutput::kCanvas);
    // Cover settings come from the same visual parameter set as the planner.
    request.settings.canvas_paper = params.value("canvasPaper", std::string("A4"));
    request.settings.book_paper = params.value("bookPaper", std::string("A4"));
    request.settings.book_landscape = optional_bool(params, "bookLandscape", true);
    request.settings.show_flap = optional_bool(params, "showFlap", true);
    request.settings.spine_width_mm = params.value("spineWidthMm", 10.0);
    request.settings.dpi = optional_int(params, "dpi", 300);
    request.settings.mode = optional_bool(params, "puzzleMode", false) ? core::CoverMode::kPuzzle
                                                                      : core::CoverMode::kNormal;
    request.settings.double_export = optional_bool(params, "doubleExport", false);
    request.settings.crop_marks = optional_bool(params, "cropMarks", false);
    request.settings.hide_horizontal_crop_marks =
        optional_bool(params, "hideHorizontalCropMarks", false);
    request.settings.show_guides = false;  // guides are preview only
    request.settings.spine_color = params.value("spineColor", std::string("#cccccc"));
    request.base_name = params.value("baseName", std::string("封面"));
    request.jpeg = params.value("format", std::string("png")) == "jpg" ||
                   params.value("format", std::string("png")) == "jpeg";

    if (params.contains("images") && params["images"].is_object()) {
      struct RegionMap {
        const char* key;
        core::CoverRegion region;
      };
      const std::vector<RegionMap> regions = {
          {"leftCover", core::CoverRegion::kLeftCover},
          {"rightCover", core::CoverRegion::kRightCover},
          {"leftFlap", core::CoverRegion::kLeftFlap},
          {"rightFlap", core::CoverRegion::kRightFlap},
          {"spine", core::CoverRegion::kSpine},
      };
      for (const RegionMap& mapping : regions) {
        if (!params["images"].contains(mapping.key)) {
          continue;
        }
        const Json& value = params["images"][mapping.key];
        if (!value.is_string() || value.get<std::string>().empty()) {
          continue;
        }
        const std::string raw = value.get<std::string>();
        // Each region image is either a file id from a native dialog or a path already
        // covered by an authorised grant. A cover region cannot name an arbitrary path:
        // that would let the page read any image on the machine through the export.
        std::string resolved_path;
        bool authorised = false;
        if (raw.rfind("file-", 0) == 0) {
          const auto resolved = resolve_file_grant(raw);
          if (!resolved.ok()) {
            return Json{{"__error", error_body(resolved.error())}};
          }
          resolved_path = *resolved;
          authorised = true;
        } else {
          const auto absolute = adapters::win32::absolute_path(raw, false);
          if (!absolute.ok()) {
            return Json{{"__error", error_body(absolute.error())}};
          }
          resolved_path = *absolute;
          std::lock_guard<std::mutex> lock(grants_mutex_);
          for (const auto& [id, grant] : grants_) {
            const auto under = adapters::win32::is_same_or_under(resolved_path, grant.utf8_path);
            if (under.ok() && *under) {
              authorised = true;
              break;
            }
          }
        }
        if (!authorised) {
          return Json{{"__error", error_body(core::Error::make(
                                      core::ErrorCode::kPermissionDenied,
                                      "封面区域图片不在已授权范围内，请使用「选择图片」。",
                                      raw))}};
        }
        CoverInputImage input;
        input.region = mapping.region;
        input.utf8_path = resolved_path;
        request.images.push_back(std::move(input));
      }
    }
    estimated_memory_mb = 512.0;
    body = [request](JobProgress& progress, const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = export_cover(
          request,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      outcome.state = JobState::kSucceeded;
      outcome.produced_paths = summary->summary.produced_names;
      return outcome;
    };
  } else if (operation == "runBatch") {
    if (output_path.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少批处理根目录授权。"))}};
    }
    if (!params.contains("steps") || !params["steps"].is_array()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, "缺少 steps。"))}};
    }
    std::vector<PipelineStep> steps;
    for (const Json& item : params["steps"]) {
      if (!item.is_object() || !item.contains("operation")) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInvalidArgument,
                                    "steps 每项必须包含 operation。"))}};
      }
      BatchOperation parsed;
      if (!parse_batch_operation(item["operation"].get<std::string>(), parsed)) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kInvalidArgument,
                                    "未知的批处理步骤：" +
                                        item["operation"].get<std::string>()))}};
      }
      PipelineStep step;
      step.operation = parsed;
      step.keep_output = item.value("keep", false);
      steps.push_back(step);
    }

    const auto options = pipeline_options_from_params(params);
    if (!options.ok()) {
      return Json{{"__error", error_body(options.error())}};
    }
    const PipelineOptions pipeline_options = *options;

    // Validate before queueing: an impossible pipeline must be rejected here, not halfway
    // through a book's filesystem.
    const auto validation = validate_pipeline(steps, pipeline_options.collage.print_order);
    if (!validation.ok) {
      std::string message = "批处理步骤配置无效：";
      for (std::size_t index = 0; index < validation.problems.size(); ++index) {
        if (index != 0) {
          message += "；";
        }
        message += validation.problems[index];
      }
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument, message))}};
    }

    const std::string batch_root = output_path;

    estimated_memory_mb = 512.0;
    body = [batch_root, steps, pipeline_options](JobProgress& progress,
                                                 const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = run_pipeline(
          batch_root, steps, pipeline_options,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      // A batch where every book failed is a failure, not a quiet success -- and a batch
      // where SOME books failed must not be reported as a clean success either. The old
      // rule (`succeeded_books > 0 ? succeeded : failed`) turned "one of nine worked" into
      // "完成", which is exactly the kind of summary the docs forbid.
      if (summary->cancelled) {
        outcome.state = JobState::kCancelled;
        outcome.error = core::Error::make(core::ErrorCode::kCancelled, "批处理已取消。");
      } else if (summary->succeeded_books == 0) {
        outcome.state = JobState::kFailed;
        outcome.error = core::Error::make(core::ErrorCode::kInternalError,
                                          "所有书籍都处理失败。",
                                          "failed=" + std::to_string(summary->failed_books));
      } else if (summary->failed_books > 0) {
        outcome.state = JobState::kPartial;
        outcome.error = core::Error::make(
            core::ErrorCode::kInternalError, "部分书籍处理失败。",
            "succeeded=" + std::to_string(summary->succeeded_books) +
                "; failed=" + std::to_string(summary->failed_books));
      } else {
        outcome.state = JobState::kSucceeded;
      }
      for (const BookResult& book : summary->books) {
        // Per-book item results so the page can list each book and its outcome instead of
        // parsing warning strings.
        std::string detail;
        if (!book.succeeded) {
          detail = book.failure_reason;
        }
        outcome.items.push_back(JobItemResult{book.book_name, book.book_directory,
                                              book.succeeded ? "done" : "failed", detail});
        if (!book.succeeded) {
          outcome.warnings.push_back(book.book_name + "：失败（" + book.failure_reason + "）");
        }
        std::vector<std::string> reported;
        for (const StepResult& step : book.steps) {
          for (const std::string& warning : step.warnings) {
            if (std::ranges::find(reported, warning) == reported.end()) {
              reported.push_back(warning);
              outcome.warnings.push_back(book.book_name + "：" + warning);
            }
          }
          if (!step.succeeded && !step.blocked) {
            outcome.warnings.push_back(std::string("  步骤 ") +
                                       batch_operation_label(step.operation) + " 失败：" +
                                       step.error);
          }
        }
      }
      return outcome;
    };
  } else if (operation == "organizeOutput") {
    // Execution must name the plan the host produced and the user confirmed.
    //
    // Before this the page re-sent its own `path + keep` list, so "what the user approved"
    // and "what ran" were two separate descriptions that nothing compared: a directory
    // replaced after the preview was moved as if it were the previewed one, and a target
    // entry created in between silently turned a planned move into a skip. Now the host
    // holds the plan, refuses an unknown or superseded id (03 §4 STALE_VERSION), and
    // re-verifies source fingerprints, destinations and conflict state before moving.
    core::Error organize_error;
    const std::string plan_id = require_string(params, "planId", organize_error);
    if (!organize_error.message.empty()) {
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kInvalidArgument,
                                  "整理必须使用已确认的操作计划：缺少 planId。"))}};
    }

    OrganizeRequest request;
    OrganizeSummary confirmed;
    {
      std::lock_guard<std::mutex> lock(organize_mutex_);
      const auto found = organize_plans_.find(plan_id);
      if (found == organize_plans_.end()) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kStaleVersion,
                                    "整理计划已失效，请重新扫描并生成预览。"))}};
      }
      const auto expected = optional_int(params, "planVersion", -1);
      if (expected >= 0 && expected != found->second.version) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kStaleVersion,
                                    "整理计划版本已过期，请重新生成预览。",
                                    "expected=" + std::to_string(expected) +
                                        "; current=" + std::to_string(found->second.version)))}};
      }
      if (found->second.consumed) {
        return Json{{"__error", error_body(core::Error::make(
                                    core::ErrorCode::kStaleVersion,
                                    "该整理计划已经执行过，请重新扫描。"))}};
      }
      request = found->second.request;
      confirmed = found->second.summary;
      // Mark it consumed up front: a second confirm of the same plan would otherwise race
      // the first and try to move directories that are already gone.
      organize_plans_[plan_id].consumed = true;
    }

    // Re-derive the plan from the filesystem now and compare with what was confirmed.
    const OrganizePlanDrift drift = verify_organize_plan(request, confirmed);
    if (!drift.ok) {
      std::string details;
      for (std::size_t index = 0; index < drift.changes.size(); ++index) {
        if (index != 0) {
          details += "；";
        }
        details += drift.changes[index];
      }
      return Json{{"__error", error_body(core::Error::make(
                                  core::ErrorCode::kSourceChanged,
                                  "预览之后来源或目标发生了变化，已停止执行。请重新扫描并预览。",
                                  details))}};
    }

    body = [request](JobProgress& progress, const CancelToken& cancel) {
      JobOutcome outcome;
      const auto summary = execute_organize(
          request,
          [&progress](const std::string& phase, std::int64_t done, std::int64_t total) {
            progress.phase = phase;
            progress.completed = done;
            progress.total = total;
          },
          cancel);
      if (!summary.ok()) {
        outcome.state = summary.error().code == core::ErrorCode::kCancelled
                            ? JobState::kCancelled
                            : JobState::kFailed;
        outcome.error = summary.error();
        return outcome;
      }
      // The state must describe what actually happened. It used to be unconditionally
      // kSucceeded, so a run where every move failed, or one that was cancelled after the
      // first item, still told the user "整理完成".
      outcome.state = job_state_for_organize(*summary);
      for (const OrganizeOperation& item : summary->operations) {
        if (item.performed) {
          outcome.produced_paths.push_back(item.destination);
        }
      }
      outcome.warnings = summary->warnings;
      // Per-item detail, so the UI can show success/skip/failure/not-attempted rather than
      // one summary line.
      for (const OrganizeOperation& item : summary->operations) {
        JobItemResult result;
        result.source = item.source;
        result.destination = item.destination;
        result.state = organize_state_name(item.state);
        result.message = item.error.empty() ? item.method : item.error;
        outcome.items.push_back(std::move(result));
      }
      if (outcome.state == JobState::kFailed) {
        outcome.error = core::Error::make(
            core::ErrorCode::kInternalError, "整理失败：没有目录被成功移动。",
            "failed=" + std::to_string(summary->failed) +
                "; skipped=" + std::to_string(summary->skipped));
      } else if (outcome.state == JobState::kPartial) {
        outcome.error = core::Error::make(
            core::ErrorCode::kInternalError,
            summary->cancelled ? "整理已取消，仅部分目录完成移动。" : "部分目录未能整理。",
            "done=" + std::to_string(summary->done) + "; failed=" +
                std::to_string(summary->failed) + "; skipped=" +
                std::to_string(summary->skipped) + "; notAttempted=" +
                std::to_string(summary->not_attempted));
      }
      return outcome;
    };
  } else {
    // Valid operation name, but its native implementation is not wired.  Saying so is the
    // honest answer; inventing a job id for work that never happens is not.
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInternalError,
                                "该任务类型的原生导出尚未接入：" + operation))}};
  }

  JobRequest request;
  request.operation = operation;
  request.estimated_memory_mb = estimated_memory_mb;
  request.body = std::move(body);
  const auto job_id = jobs_->submit(std::move(request));
  if (!job_id.ok()) {
    return Json{{"__error", error_body(job_id.error())}};
  }
  return Json{{"jobId", *job_id}};
}

Json CommandRouter::jobs_get(const Json& params) {
  core::Error error;
  const std::string job_id = require_string(params, "jobId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  if (jobs_ == nullptr) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInternalError, "任务管理器不可用。"))}};
  }
  const auto snapshot = jobs_->get(job_id);
  if (!snapshot.has_value()) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInvalidArgument, "未知的任务。"))}};
  }
  Json payload;
  payload["jobId"] = snapshot->job_id;
  payload["operation"] = snapshot->operation;
  payload["state"] = job_state_name(snapshot->state);
  payload["phase"] = snapshot->phase;
  payload["completed"] = snapshot->completed;
  payload["total"] = snapshot->total < 0 ? Json(nullptr) : Json(snapshot->total);
  if (!snapshot->outcome.produced_paths.empty()) {
    payload["producedPaths"] = snapshot->outcome.produced_paths;
  }
  // The error and warnings are part of the query result, not just the event: a page that
  // reconnects (or polls after the event was coalesced) must still be able to explain a
  // failure. 03 §4 requires the terminal state to agree between events and queries.
  if (!snapshot->outcome.error.message.empty()) {
    payload["error"] = error_body(snapshot->outcome.error);
  }
  if (!snapshot->outcome.warnings.empty()) {
    Json warnings = Json::array();
    for (const std::string& warning : snapshot->outcome.warnings) {
      warnings.push_back(warning);
    }
    payload["warnings"] = std::move(warnings);
  }
  if (!snapshot->outcome.items.empty()) {
    Json items = Json::array();
    for (const JobItemResult& item : snapshot->outcome.items) {
      Json entry{{"source", item.source}, {"state", item.state}};
      if (!item.destination.empty()) {
        entry["destination"] = item.destination;
      }
      if (!item.message.empty()) {
        entry["message"] = item.message;
      }
      items.push_back(std::move(entry));
    }
    payload["items"] = std::move(items);
  }
  if (!snapshot->outcome.artifact_set_id.empty()) {
    payload["artifactSetId"] = snapshot->outcome.artifact_set_id;
  }
  return payload;
}

Json CommandRouter::jobs_cancel(const Json& params) {
  core::Error error;
  const std::string job_id = require_string(params, "jobId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  if (jobs_ == nullptr) {
    return Json{{"__error", error_body(core::Error::make(
                                core::ErrorCode::kInternalError, "任务管理器不可用。"))}};
  }
  // Cancelling is a REQUEST: the response says whether the request was accepted, not that
  // the job has stopped.
  const bool accepted = jobs_->cancel(job_id);
  return Json{{"cancelRequested", accepted}};
}

Json CommandRouter::jobs_list(const Json& params) {
  (void)params;
  if (jobs_ == nullptr) {
    return Json{{"jobs", Json::array()}};
  }
  Json jobs = Json::array();
  for (const JobSnapshot& snapshot : jobs_->list()) {
    jobs.push_back(Json{
        {"jobId", snapshot.job_id},
        {"operation", snapshot.operation},
        {"state", job_state_name(snapshot.state)},
        {"completed", snapshot.completed},
        {"total", snapshot.total < 0 ? Json(nullptr) : Json(snapshot.total)},
    });
  }
  return Json{{"jobs", std::move(jobs)}};
}

Json CommandRouter::outputs_preflight(const Json& params) {
  core::Error error;
  const std::string target_grant = require_string(params, "outputGrantId", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto resolved = resolve_grant(target_grant);
  if (!resolved.ok()) {
    return Json{{"__error", error_body(resolved.error())}};
  }
  std::string source_path;
  if (params.contains("sourceGrantId") && params["sourceGrantId"].is_string()) {
    const auto source = resolve_grant(params["sourceGrantId"].get<std::string>());
    if (source.ok()) {
      source_path = *source;
    }
  }

  FileOutputService service;
  const auto report = service.preflight(source_path, *resolved,
                                        params.value("estimatedBytes", 0ull));
  if (!report.ok()) {
    return Json{{"__error", error_body(report.error())}};
  }
  Json problems = Json::array();
  for (const std::string& problem : report->problems) {
    problems.push_back(problem);
  }
  Json warnings = Json::array();
  for (const std::string& warning : report->warnings) {
    warnings.push_back(warning);
  }
  return Json{{"ok", report->ok},
              {"problems", std::move(problems)},
              {"warnings", std::move(warnings)},
              {"availableBytes", report->raw.available_bytes}};
}

Json CommandRouter::outputs_recover(const Json& params) {
  core::Error error;
  const std::string manifest_path = require_string(params, "manifestPath", error);
  if (!error.message.empty()) {
    return Json{{"__error", error_body(error)}};
  }
  const auto report = inspect_interrupted_run(manifest_path);
  if (!report.ok()) {
    return Json{{"__error", error_body(report.error())}};
  }
  Json committed = Json::array();
  for (const std::string& file : report->committed_files) {
    committed.push_back(file);
  }
  Json missing = Json::array();
  for (const std::string& file : report->missing_files) {
    missing.push_back(file);
  }
  return Json{{"committed", report->committed},
              {"committedFiles", std::move(committed)},
              {"missingFiles", std::move(missing)},
              {"recommendation", report->recommendation}};
}

}  // namespace ccs::app

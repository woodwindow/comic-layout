// Project persistence: `.ccsproject.json` load/save and legacy config migration.
//
// The development docs require:
//
//   * 02 §7: JSON writes use a same-directory temp file, a flush, and a replace, so a crash
//     or a full disk leaves either the old valid file or the new one -- never a truncated
//     file that parses as empty;
//   * 02 §7: projects store RELATIVE asset references plus necessary external references,
//     and missing assets enter a relink state; temporary grant ids are NOT persisted,
//     because the next process has different grants;
//   * 04 §9: importing a legacy `config.json` reads it read-only and produces a NEW file
//     with a schemaVersion, preserving unknown fields and reporting migration warnings;
//   * 01 §9: `config.json`, `utils.DEFAULT_CONFIG` and `CollageSettings` disagree, so the
//     migration records which source produced each value rather than silently picking one.
#ifndef CCS_APP_PROJECT_STORE_H_
#define CCS_APP_PROJECT_STORE_H_

#include <cstdint>
#include <string>
#include <vector>

#include "ccs/core/imposition.h"
#include "ccs/core/paper.h"
#include "ccs/core/recipe.h"
#include "ccs/core/result.h"

namespace ccs::app {

// Current project schema version.  A file with a different version is migrated or refused
// explicitly, never guessed at.
constexpr int kProjectSchemaVersion = 1;

// How an asset reference resolved when the project was opened.
enum class AssetLinkState : std::uint8_t {
  kLinked,
  kMissing,   // the file is gone; the UI must offer a relink
  kChanged,   // the file exists but its stamp differs: the user must decide
};

struct ProjectAssetRef {
  std::string asset_id;
  // Relative to the project file's directory when possible, so a project folder can be
  // moved or copied; absolute only when it lives on another volume.
  std::string relative_path;
  bool absolute = false;
  std::string display_name;
  std::int32_t width = 0;
  std::int32_t height = 0;
  // Fingerprint at save time; used to detect a changed source, not to prove equality.
  std::uint64_t size_bytes = 0;
  std::int64_t modified_ticks = 0;
  AssetLinkState link_state = AssetLinkState::kLinked;
};

// The persisted recipe: the collage settings plus the cover settings, so reopening a
// project restores every workspace's parameters, not just the collage page.
struct ProjectRecipes {
  core::CollageRecipe collage;
  std::vector<core::PageOptions> collage_page_options;
  // Cover parameters, kept as plain values so the file stays readable.
  std::string cover_canvas_paper = "A4";
  std::string cover_book_paper = "A4";
  bool cover_book_landscape = true;
  bool cover_show_flap = true;
  double cover_spine_width_mm = 10.0;
  int cover_dpi = 300;
  bool cover_puzzle_mode = false;
  bool cover_double_export = false;
  bool cover_crop_marks = false;
  std::string cover_spine_color = "#cccccc";
};

struct Project {
  std::string schema_version = std::to_string(kProjectSchemaVersion);
  std::string project_id;
  std::string title;
  std::vector<ProjectAssetRef> assets;
  std::vector<std::string> ordered_asset_ids;
  // Ordered selection: a list, not a set, because click order is meaningful.
  std::vector<std::string> selected_asset_ids;
  ProjectRecipes recipes;
  // Which workspace was open, so reopening resumes where the user left off.
  std::string active_workspace = "sort";
  // Unknown fields from a newer version are preserved verbatim so a round-trip through an
  // older build does not destroy them.
  std::string preserved_unknown_json;
};

// Result of loading: the project plus whatever the caller must tell the user.
struct ProjectLoadResult {
  Project project;
  std::vector<std::string> warnings;
  std::int32_t missing_asset_count = 0;
  std::int32_t changed_asset_count = 0;
};

// Save atomically.  The path must end in `.ccsproject.json`.
[[nodiscard]] core::Result<void> save_project(const std::string& utf8_path,
                                              const Project& project);

// Load and resolve asset references relative to the project file's directory.  A missing
// asset is marked and counted, not dropped: dropping it would silently change the page
// order of an existing book.
[[nodiscard]] core::Result<ProjectLoadResult> load_project(const std::string& utf8_path);

// ---- legacy config migration --------------------------------------------

// One field that the migration changed, and why.
struct MigrationNote {
  std::string field;
  std::string from;    // legacy value, as text
  std::string to;      // new value, as text
  std::string reason;
};

struct MigrationResult {
  ProjectRecipes recipes;
  std::vector<MigrationNote> notes;
  std::vector<std::string> warnings;
  // Fields the legacy file had that the new schema has no home for; preserved in the
  // project's unknown-field blob so nothing is lost.
  std::string preserved_json;
  core::RecipeDefaults origin = core::RecipeDefaults::kSettingsDataclass;
};

// Migrate a legacy `config.json`.  The input is only ever read.
[[nodiscard]] core::Result<MigrationResult> migrate_legacy_config(const std::string& utf8_path);

// Migrate from config text directly (used by tests and by "paste config" support).
[[nodiscard]] core::Result<MigrationResult> migrate_legacy_config_text(const std::string& json);

}  // namespace ccs::app

#endif  // CCS_APP_PROJECT_STORE_H_

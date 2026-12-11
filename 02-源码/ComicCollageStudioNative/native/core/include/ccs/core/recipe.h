// Collage recipe model and validation.
//
// The legacy defaults are NOT uniform: utils.DEFAULT_CONFIG, config.json and
// CollageSettings() disagree on several fields (spacing 95 vs 60, margin 55 vs 80,
// orientation portrait vs landscape, base_mode 骑马钉 vs 自然顺序,
// page_offset_y 46 vs -10 vs 0).  Rather than pick one and call it "the" legacy
// default, the recipe records which shape it came from (see RecipeDefaults) and
// the migration layer reports the differences.  See COMPATIBILITY_DIFFS.md.
#ifndef CCS_CORE_RECIPE_H_
#define CCS_CORE_RECIPE_H_

#include <cstdint>
#include <string>

#include "ccs/core/result.h"

namespace ccs::core {

enum class Orientation : std::uint8_t { kLandscape, kPortrait };

// Reading direction / gutter side.  "japanese" is right-to-left (右开,
// right-to-left page turn), "chinese" is left-to-right.
enum class ReadingMode : std::uint8_t { kJapanese, kChinese };

// Mirrors the legacy Chinese UI strings so config migration is unambiguous.
enum class BaseMode : std::uint8_t { kNatural, kSaddleStitch, kVerticalSingle };

enum class PrintOrder : std::uint8_t { kNormal, kDoublePage, kSinglePage };
enum class ImpositionVersion : std::uint8_t { kLegacy, kCorrected };
enum class PageFit : std::uint8_t { kFill, kContain, kGutter };
enum class SplitPart : std::uint8_t { kNone, kLeft, kRight };

[[nodiscard]] const char* imposition_version_name(ImpositionVersion value) noexcept;
[[nodiscard]] bool parse_imposition_version(const std::string& text,
                                            ImpositionVersion& out) noexcept;
[[nodiscard]] const char* page_fit_name(PageFit value) noexcept;
[[nodiscard]] const char* split_part_name(SplitPart value) noexcept;

[[nodiscard]] const char* orientation_name(Orientation value) noexcept;
[[nodiscard]] const char* reading_mode_name(ReadingMode value) noexcept;
[[nodiscard]] const char* base_mode_name(BaseMode value) noexcept;      // ASCII tag
[[nodiscard]] const char* base_mode_label(BaseMode value) noexcept;     // legacy Chinese label
[[nodiscard]] const char* print_order_name(PrintOrder value) noexcept;
[[nodiscard]] const char* print_order_label(PrintOrder value) noexcept;

[[nodiscard]] bool parse_orientation(const std::string& text, Orientation& out) noexcept;
[[nodiscard]] bool parse_reading_mode(const std::string& text, ReadingMode& out) noexcept;
[[nodiscard]] bool parse_base_mode(const std::string& label, BaseMode& out) noexcept;
[[nodiscard]] bool parse_print_order(const std::string& label, PrintOrder& out) noexcept;

// Where a recipe's numeric defaults came from.  The legacy program has three
// mutually inconsistent sources; the migration path records which one produced a
// given recipe instead of silently normalising them into one.
enum class RecipeDefaults : std::uint8_t {
  kSettingsDataclass,  // collage_engine.CollageSettings field defaults
  kUtilsDefaultConfig, // utils.DEFAULT_CONFIG
  kShippedConfigJson,  // the config.json shipped beside the legacy executable
};

// Everything the collage engine needs.  Deliberately a plain value type: the
// planner takes it by const reference and never mutates it, so a running export
// keeps the snapshot it started with.
struct CollageRecipe {
  std::string paper = "A4";
  Orientation orientation = Orientation::kLandscape;
  ReadingMode reading_mode = ReadingMode::kJapanese;

  // Legacy layout units.  These are NOT millimetres: they are scaled by
  // canvas_width / 3508 in the layout stage and truncated to integers.  Keeping
  // the raw values here is what makes legacy-v1 reproducible.
  std::int32_t spacing = 60;
  std::int32_t margin = 80;
  std::int32_t page_font_size = 40;
  std::int32_t page_offset_x = 0;
  std::int32_t page_offset_y = -10;

  // Written into the PNG metadata only; never changes collage pixel dimensions.
  std::int32_t dpi = 300;

  BaseMode base_mode = BaseMode::kNatural;
  PrintOrder print_order = PrintOrder::kNormal;
  ImpositionVersion imposition_version = ImpositionVersion::kLegacy;

  std::int32_t sheets_per_group = 4;
  std::int32_t name_digits = 3;
  std::int32_t start_num = 1;
  bool fill_blank = true;

  // The legacy UI still shows an extension selector, but the export path writes
  // PNG regardless.  Recorded as ".png" and validated to keep that meaning.
  std::string extension = ".png";

  bool show_page_num = true;

  // Reference lines are a preview overlay only; they must never reach an export.
  bool show_guides = false;

  std::string font_path;  // empty means "use the legacy default chain"

  std::int32_t threads = 4;

  // Provenance for the numeric defaults above.
  RecipeDefaults defaults_origin = RecipeDefaults::kSettingsDataclass;
};

// Apply the same normalisation the legacy CollageSettings.normalized() does:
// clamp enumerations and small integers, leave every geometry formula untouched.
[[nodiscard]] CollageRecipe normalise(const CollageRecipe& recipe);

// Validation that the legacy program performed lazily (and sometimes not at
// all).  Returns an Error describing the first problem found.
[[nodiscard]] Result<void> validate_recipe(const CollageRecipe& recipe);

// The three legacy default sets, for migration and the differences report.
[[nodiscard]] CollageRecipe legacy_defaults(RecipeDefaults which);

// Logical pages per canvas: 2 for landscape, 4 for portrait.
[[nodiscard]] std::int32_t pages_per_canvas(Orientation orientation) noexcept;

// Physical sheets per group -> logical pages per signature group.
[[nodiscard]] std::int32_t group_size_pages(std::int32_t sheets_per_group) noexcept;

}  // namespace ccs::core

#endif  // CCS_CORE_RECIPE_H_

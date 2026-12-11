// Project persistence and legacy config migration.
//
// The behaviours verified here are the ones the docs single out:
//   * an atomic save leaves either the old valid project or the new one, never a truncation;
//   * asset references are relative so a project folder can be moved;
//   * a missing or changed asset is MARKED, not dropped, because dropping it would silently
//     change a book's page order;
//   * an unknown schema version is refused rather than misread;
//   * a legacy config.json is read only, and its quirks (numbers stored as strings, unknown
//     paper names, the ext option that never actually applied) are reported as notes.
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/project_store.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

using ccs::adapters::win32::create_directories;

using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;
using ccs::adapters::win32::write_file_atomic;
using ccs::app::AssetLinkState;
using ccs::app::kProjectSchemaVersion;
using ccs::app::load_project;
using ccs::app::migrate_legacy_config;
using ccs::app::migrate_legacy_config_text;
using ccs::app::Project;
using ccs::app::ProjectAssetRef;
using ccs::app::save_project;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/project_test"; }

struct RootReset {
  RootReset() {
    remove_directory_tree(test_root());
    create_directories(test_root());
  }
};

bool ensure_root() {
  static RootReset reset;
  (void)reset;
  return ccs::adapters::win32::is_directory(test_root());
}

std::string make_dir(const std::string& name) {
  ensure_root();
  const std::string path = join_path(test_root(), name);
  remove_directory_tree(path);
  create_directories(path);
  return path;
}

void write_png(const std::string& path, int width, int height) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.assign(image.byte_size(), 128);
  for (std::size_t i = 3; i < image.pixels.size(); i += 4) {
    image.pixels[i] = 255;
  }
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  options.dpi = 300;
  (void)ccs::ports::write_image_file(path, image, options);
}

ProjectAssetRef make_ref(const std::string& asset_id, const std::string& absolute) {
  ProjectAssetRef ref;
  ref.asset_id = asset_id;
  ref.relative_path = ccs::adapters::win32::file_name(absolute);
  ref.absolute = false;
  ref.display_name = ref.relative_path;
  ref.width = 400;
  ref.height = 600;
  const auto stat = ccs::adapters::win32::stat_path(absolute);
  if (stat.ok()) {
    ref.size_bytes = stat->size_bytes;
    ref.modified_ticks = stat->modified_ticks;
  }
  return ref;
}

}  // namespace

TEST_CASE("a project round-trips through save and load") {
  const std::string dir = make_dir("roundtrip");
  write_png(join_path(dir, "p001.png"), 400, 600);
  write_png(join_path(dir, "p002.png"), 400, 600);
  const std::string project_path = join_path(dir, "book.ccsproject.json");

  Project project;
  project.schema_version = std::to_string(kProjectSchemaVersion);
  project.project_id = "project-1";
  project.title = "测试书籍";
  project.active_workspace = "collage";
  project.assets = {
      make_ref("a1", join_path(dir, "p001.png")),
      make_ref("a2", join_path(dir, "p002.png")),
  };
  project.ordered_asset_ids = {"a1", "a2"};
  project.selected_asset_ids = {"a2"};
  project.recipes.collage.paper = "A3";
  project.recipes.collage.margin = 111;
  project.recipes.collage.spacing = 77;
  project.recipes.collage.orientation = ccs::core::Orientation::kPortrait;
  project.recipes.cover_spine_width_mm = 22.5;

  const auto saved = save_project(project_path, project);
  CHECK(saved.ok());
  if (!saved.ok()) {
    std::printf("  save error: %s\n", saved.error().message.c_str());
    return;
  }
  CHECK(is_file(project_path));

  const auto loaded = load_project(project_path);
  CHECK(loaded.ok());
  if (!loaded.ok()) {
    std::printf("  load error: %s\n", loaded.error().message.c_str());
    return;
  }
  const Project& back = loaded->project;
  CHECK_EQ(back.project_id, std::string("project-1"));
  CHECK_EQ(back.title, std::string("测试书籍"));
  CHECK_EQ(back.active_workspace, std::string("collage"));
  CHECK_EQ(back.assets.size(), std::size_t{2});
  CHECK_EQ(back.ordered_asset_ids.size(), std::size_t{2});
  CHECK_EQ(back.selected_asset_ids.size(), std::size_t{1});
  CHECK(back.selected_asset_ids[0] == "a2");
  // The recipe survives with the exact values, including the non-default paper.
  CHECK_EQ(back.recipes.collage.paper, std::string("A3"));
  CHECK_EQ(back.recipes.collage.margin, 111);
  CHECK_EQ(back.recipes.collage.spacing, 77);
  CHECK(back.recipes.collage.orientation == ccs::core::Orientation::kPortrait);
  CHECK_NEAR(back.recipes.cover_spine_width_mm, 22.5, 1e-9);
  // Nothing is missing or changed on a fresh save.
  CHECK_EQ(loaded->missing_asset_count, 0);
  CHECK_EQ(loaded->changed_asset_count, 0);
}

TEST_CASE("asset references are stored relative to the project file") {
  const std::string dir = make_dir("relative");
  write_png(join_path(dir, "page.png"), 300, 400);
  const std::string project_path = join_path(dir, "rel.ccsproject.json");

  Project project;
  project.schema_version = std::to_string(kProjectSchemaVersion);
  ProjectAssetRef ref = make_ref("a1", join_path(dir, "page.png"));
  // Deliberately store just the file name, which is what a same-folder project should do.
  ref.relative_path = "page.png";
  project.assets.push_back(ref);

  CHECK(save_project(project_path, project).ok());

  const auto bytes = ccs::adapters::win32::read_file(project_path);
  CHECK(bytes.ok());
  if (bytes.ok()) {
    const std::string text(bytes->begin(), bytes->end());
    // The absolute directory must NOT appear: that would break if the folder moved.
    CHECK(text.find("relativePath") != std::string::npos);
    CHECK(text.find(dir) == std::string::npos);
  }

  const auto loaded = load_project(project_path);
  CHECK(loaded.ok());
  if (loaded.ok()) {
    CHECK_EQ(loaded->missing_asset_count, 0);
    CHECK(loaded->project.assets[0].link_state == AssetLinkState::kLinked);
  }
}

TEST_CASE("a missing asset is marked and counted, never silently dropped") {
  const std::string dir = make_dir("missing");
  const std::string present = join_path(dir, "present.png");
  write_png(present, 300, 400);
  const std::string project_path = join_path(dir, "missing.ccsproject.json");

  Project project;
  project.schema_version = std::to_string(kProjectSchemaVersion);
  project.assets = {
      make_ref("a1", present),
      make_ref("a2", join_path(dir, "gone.png")),  // never created
  };
  CHECK(save_project(project_path, project).ok());

  const auto loaded = load_project(project_path);
  CHECK(loaded.ok());
  if (!loaded.ok()) {
    return;
  }
  // Both entries survive; the missing one is flagged so the UI can offer a relink.
  CHECK_EQ(loaded->project.assets.size(), std::size_t{2});
  CHECK_EQ(loaded->missing_asset_count, 1);
  CHECK(loaded->project.assets[0].link_state == AssetLinkState::kLinked);
  CHECK(loaded->project.assets[1].link_state == AssetLinkState::kMissing);
  CHECK(!loaded->warnings.empty());
}

TEST_CASE("a changed asset is detected by size or modification time") {
  const std::string dir = make_dir("changed");
  const std::string path = join_path(dir, "changing.png");
  write_png(path, 300, 400);
  const std::string project_path = join_path(dir, "changed.ccsproject.json");

  Project project;
  project.schema_version = std::to_string(kProjectSchemaVersion);
  project.assets = {make_ref("a1", path)};
  CHECK(save_project(project_path, project).ok());

  // Rewrite the file with different dimensions, changing both size and stamp.
  write_png(path, 500, 700);

  const auto loaded = load_project(project_path);
  CHECK(loaded.ok());
  if (!loaded.ok()) {
    return;
  }
  CHECK_EQ(loaded->changed_asset_count, 1);
  CHECK(loaded->project.assets[0].link_state == AssetLinkState::kChanged);
  CHECK(!loaded->warnings.empty());
}

TEST_CASE("an unsupported schema version is refused rather than misread") {
  const std::string dir = make_dir("version");
  const std::string path = join_path(dir, "future.ccsproject.json");
  const std::string text = R"({"schemaVersion": "99", "projectId": "x", "assets": []})";
  const std::vector<std::uint8_t> bytes(text.begin(), text.end());
  CHECK(write_file_atomic(path, bytes).ok());

  const auto loaded = load_project(path);
  CHECK(!loaded.ok());
  if (!loaded.ok()) {
    CHECK(loaded.error().code == ccs::core::ErrorCode::kUnsupportedProtocol);
  }
}

TEST_CASE("a corrupt project file is rejected, not treated as empty") {
  const std::string dir = make_dir("corrupt");
  const std::string path = join_path(dir, "bad.ccsproject.json");
  const std::string text = "this is not json";
  const std::vector<std::uint8_t> bytes(text.begin(), text.end());
  CHECK(write_file_atomic(path, bytes).ok());

  const auto loaded = load_project(path);
  CHECK(!loaded.ok());
}

TEST_CASE("a save failure leaves the previous valid project intact") {
  // The atomic write means a failure cannot destroy the old file.  Verify by pointing a
  // save at a path inside a file (impossible directory), then confirming the original is
  // still readable.
  const std::string dir = make_dir("atomic");
  const std::string path = join_path(dir, "keep.ccsproject.json");

  Project project;
  project.schema_version = std::to_string(kProjectSchemaVersion);
  project.project_id = "keep-me";
  CHECK(save_project(path, project).ok());

  // Now attempt a save to an impossible path: a FILE used as a directory.
  const std::string blocker = join_path(dir, "blocker");
  const std::vector<std::uint8_t> junk = {'x'};
  CHECK(write_file_atomic(blocker, junk).ok());
  const std::string impossible = join_path(join_path(blocker, "sub"), "x.ccsproject.json");
  const auto failed = save_project(impossible, project);
  CHECK(!failed.ok());

  // The original project still loads.
  const auto loaded = load_project(path);
  CHECK(loaded.ok());
  if (loaded.ok()) {
    CHECK_EQ(loaded->project.project_id, std::string("keep-me"));
  }
}

TEST_CASE("unknown fields survive a load/save round trip") {
  const std::string dir = make_dir("unknown");
  const std::string path = join_path(dir, "extra.ccsproject.json");
  const std::string text = R"({
    "schemaVersion": "1",
    "projectId": "p",
    "assets": [],
    "futureField": {"nested": [1, 2, 3]},
    "anotherFutureField": "keep me"
  })";
  const std::vector<std::uint8_t> bytes(text.begin(), text.end());
  CHECK(write_file_atomic(path, bytes).ok());

  const auto loaded = load_project(path);
  CHECK(loaded.ok());
  if (!loaded.ok()) {
    return;
  }
  CHECK(!loaded->project.preserved_unknown_json.empty());

  // Saving again must keep them.
  CHECK(save_project(path, loaded->project).ok());
  const auto reread = ccs::adapters::win32::read_file(path);
  CHECK(reread.ok());
  if (reread.ok()) {
    const std::string after(reread->begin(), reread->end());
    CHECK(after.find("futureField") != std::string::npos);
    CHECK(after.find("anotherFutureField") != std::string::npos);
  }
}

// ---------------------------------------------------------------------------
// Legacy config migration
// ---------------------------------------------------------------------------

TEST_CASE("a legacy config migrates with its values preserved") {
  // This mirrors the shape of the shipped config.json, including the two quirks that must
  // be handled: numbers stored as strings, and the ext option that never applied.
  const std::string text = R"({
    "paper": "A4",
    "orientation": "portrait",
    "mode": "japanese",
    "spacing": 95,
    "margin": 55,
    "dpi": 300,
    "threads": 8,
    "font_path": "",
    "sheets_per_group": 4,
    "name_digits": 3,
    "start_num": 1,
    "fill_blank": true,
    "ext": ".png",
    "show_page_num": true,
    "page_font_size": 40,
    "page_offset_x": 0,
    "page_offset_y": 46,
    "base_mode": "\u9a91\u9a6c\u9489",
    "print_order": "\u6b63\u5e38\u987a\u5e8f",
    "show_guides": true,
    "cover_canvas_paper": "A4",
    "cover_dpi": "300",
    "cover_book_paper": "A4",
    "cover_book_orientation": "landscape",
    "cover_spine_width": "10",
    "cover_show_flap": true,
    "spine_color": "#cccccc",
    "presets": {"landscape": {"spacing": 60}},
    "version": "1.0.0"
  })";

  const auto migrated = migrate_legacy_config_text(text);
  CHECK(migrated.ok());
  if (!migrated.ok()) {
    std::printf("  %s (%s)\n", migrated.error().message.c_str(),
                migrated.error().details.c_str());
    return;
  }
  const auto& recipes = migrated->recipes;
  CHECK_EQ(recipes.collage.paper, std::string("A4"));
  CHECK(recipes.collage.orientation == ccs::core::Orientation::kPortrait);
  CHECK_EQ(recipes.collage.spacing, 95);
  CHECK_EQ(recipes.collage.margin, 55);
  CHECK_EQ(recipes.collage.page_offset_y, 46);
  CHECK(recipes.collage.base_mode == ccs::core::BaseMode::kSaddleStitch);
  CHECK(recipes.collage.print_order == ccs::core::PrintOrder::kNormal);
  CHECK(recipes.collage.show_guides);
  // The string-typed cover numbers must arrive as numbers.
  CHECK_EQ(recipes.cover_dpi, 300);
  CHECK_NEAR(recipes.cover_spine_width_mm, 10.0, 1e-9);
  // Unmapped fields are preserved, not discarded.
  CHECK(!migrated->preserved_json.empty());
  CHECK(migrated->preserved_json.find("presets") != std::string::npos);
}

TEST_CASE("a legacy config with string numbers produces migration notes") {
  const std::string text = R"({
    "paper": "A4",
    "margin": "80",
    "spacing": "60",
    "cover_spine_width": "12.5"
  })";
  const auto migrated = migrate_legacy_config_text(text);
  CHECK(migrated.ok());
  if (!migrated.ok()) {
    return;
  }
  CHECK_EQ(migrated->recipes.collage.margin, 80);
  CHECK_EQ(migrated->recipes.collage.spacing, 60);
  CHECK_NEAR(migrated->recipes.cover_spine_width_mm, 12.5, 1e-9);
  // Each conversion is recorded so the user sees why a value changed shape.
  bool margin_noted = false;
  for (const auto& item : migrated->notes) {
    if (item.field == "margin") {
      margin_noted = true;
    }
  }
  CHECK(margin_noted);
  CHECK(!migrated->notes.empty());
}

TEST_CASE("an unknown paper name falls back with a note, not silently") {
  const std::string text = R"({"paper": "Ledger", "margin": 80})";
  const auto migrated = migrate_legacy_config_text(text);
  CHECK(migrated.ok());
  if (!migrated.ok()) {
    return;
  }
  // Falls back to a known paper and says so.
  CHECK(!migrated->notes.empty());
  CHECK(migrated->recipes.collage.paper == "A4" || migrated->recipes.collage.paper == "A3");
}

TEST_CASE("the ext option is recorded as a difference rather than honoured") {
  // The legacy UI offered an extension choice but always wrote PNG.  Migrating a non-PNG
  // preference must state that, not pretend the new build will honour it.
  const std::string text = R"({"paper": "A4", "ext": ".jpg"})";
  const auto migrated = migrate_legacy_config_text(text);
  CHECK(migrated.ok());
  if (!migrated.ok()) {
    return;
  }
  CHECK_EQ(migrated->recipes.collage.extension, std::string(".png"));
  bool noted = false;
  for (const auto& item : migrated->notes) {
    if (item.field == "ext") {
      noted = true;
    }
  }
  CHECK(noted);
}

TEST_CASE("a corrupt legacy config is refused") {
  CHECK(!migrate_legacy_config_text("not json").ok());
  CHECK(!migrate_legacy_config_text("[]").ok());
  CHECK(!migrate_legacy_config_text("").ok());
}

TEST_CASE("migrating from a file reads it without modifying it") {
  const std::string dir = make_dir("legacy_file");
  const std::string path = join_path(dir, "config.json");
  const std::string text = R"({"paper": "A3", "margin": 90, "spacing": 70})";
  const std::vector<std::uint8_t> bytes(text.begin(), text.end());
  CHECK(write_file_atomic(path, bytes).ok());
  const auto before = ccs::adapters::win32::stat_path(path);
  CHECK(before.ok());

  const auto migrated = migrate_legacy_config(path);
  CHECK(migrated.ok());
  if (migrated.ok()) {
    CHECK_EQ(migrated->recipes.collage.paper, std::string("A3"));
    CHECK_EQ(migrated->recipes.collage.margin, 90);
  }
  // The legacy file is untouched: same size and stamp.
  const auto after = ccs::adapters::win32::stat_path(path);
  CHECK(after.ok());
  if (before.ok() && after.ok()) {
    CHECK_EQ(after->size_bytes, before->size_bytes);
    CHECK_EQ(after->modified_ticks, before->modified_ticks);
  }
}

TEST_CASE("a legacy config with a UTF-8 BOM is accepted") {
  const std::string dir = make_dir("bom");
  const std::string path = join_path(dir, "config.json");
  std::vector<std::uint8_t> bytes = {0xEF, 0xBB, 0xBF};
  const std::string text = R"({"paper": "A5", "margin": 40})";
  bytes.insert(bytes.end(), text.begin(), text.end());
  CHECK(write_file_atomic(path, bytes).ok());

  const auto migrated = migrate_legacy_config(path);
  CHECK(migrated.ok());
  if (migrated.ok()) {
    CHECK_EQ(migrated->recipes.collage.paper, std::string("A5"));
  }
}

CCS_TEST_MAIN()

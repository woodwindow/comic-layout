// Verify the per-workspace scan policies.
//
// The development docs specifically warn that the workspaces do NOT share one
// extension list or one sort order, and that merging them into a single default is
// a compatibility regression.  These tests pin each policy separately against the
// measured legacy behaviour.
#include "ccs/core/asset_scan.h"

#include <string>
#include <vector>

#include "test.h"

using ccs::core::is_temp_candidate;
using ccs::core::scan_accepts_name;
using ccs::core::ScannedFile;
using ccs::core::ScanPolicy;
using ccs::core::sort_by_field;
using ccs::core::sort_scanned_files;
using ccs::core::SortField;

namespace {

std::vector<std::string> names_of(const std::vector<ScannedFile>& files) {
  std::vector<std::string> names;
  names.reserve(files.size());
  for (const auto& file : files) {
    names.push_back(file.relative_name);
  }
  return names;
}

ScannedFile make_file(const std::string& name, std::uint32_t sequence, std::uint64_t size = 0,
                      std::int64_t modified = 0, std::int64_t created = 0) {
  ScannedFile file;
  file.relative_name = name;
  file.full_path = "C:/work/" + name;
  file.size_bytes = size;
  file.modified_ticks = modified;
  file.created_ticks = created;
  file.sequence = sequence;
  return file;
}

}  // namespace

TEST_CASE("general policy accepts the seven general extensions") {
  for (const char* name : {"a.png", "a.jpg", "a.jpeg", "a.bmp", "a.webp", "a.tif", "a.tiff"}) {
    CHECK(scan_accepts_name(ScanPolicy::kGeneralNatural, name));
  }
  // Not in the general list.
  CHECK(!scan_accepts_name(ScanPolicy::kGeneralNatural, "a.gif"));
  CHECK(!scan_accepts_name(ScanPolicy::kGeneralNatural, "a.txt"));
  CHECK(!scan_accepts_name(ScanPolicy::kGeneralNatural, "a.heic"));
  CHECK(!scan_accepts_name(ScanPolicy::kGeneralNatural, "noextension"));
}

TEST_CASE("the image selector list differs from the general list") {
  // This is the documented divergence: the selector includes .gif and excludes .tif.
  CHECK(scan_accepts_name(ScanPolicy::kImageSelector, "a.gif"));
  CHECK(scan_accepts_name(ScanPolicy::kImageSelector, "a.tiff"));
  CHECK(!scan_accepts_name(ScanPolicy::kImageSelector, "a.tif"));
  // And it still has the common ones.
  CHECK(scan_accepts_name(ScanPolicy::kImageSelector, "a.png"));
  CHECK(scan_accepts_name(ScanPolicy::kImageSelector, "a.webp"));
}

TEST_CASE("extension matching is case insensitive") {
  CHECK(scan_accepts_name(ScanPolicy::kGeneralNatural, "PAGE.PNG"));
  CHECK(scan_accepts_name(ScanPolicy::kGeneralNatural, "page.JpG"));
  CHECK(scan_accepts_name(ScanPolicy::kImageSelector, "page.GIF"));
  // A name that merely ends with the letters but has no dot is not accepted.
  CHECK(!scan_accepts_name(ScanPolicy::kGeneralNatural, "png"));
}

TEST_CASE("the selector sorts by lowercased bytes, not naturally") {
  // Legacy: paths.sort(key=lambda p: os.path.basename(p).lower())
  // So "10.png" sorts BEFORE "9.png".
  std::vector<ScannedFile> files = {
      make_file("9.png", 0), make_file("10.png", 1), make_file("2.png", 2),
  };
  const auto sorted = sort_scanned_files(ScanPolicy::kImageSelector, files);
  const auto names = names_of(sorted);
  CHECK_EQ(names[0], std::string("10.png"));
  CHECK_EQ(names[1], std::string("2.png"));
  CHECK_EQ(names[2], std::string("9.png"));
}

TEST_CASE("the general policy sorts naturally") {
  std::vector<ScannedFile> files = {
      make_file("9.png", 0), make_file("10.png", 1), make_file("2.png", 2),
  };
  const auto sorted = sort_scanned_files(ScanPolicy::kGeneralNatural, files);
  const auto names = names_of(sorted);
  CHECK_EQ(names[0], std::string("2.png"));
  CHECK_EQ(names[1], std::string("9.png"));
  CHECK_EQ(names[2], std::string("10.png"));
}

TEST_CASE("the filesystem-order policy preserves the recorded sequence") {
  // os.listdir order is not reproducible, so the point is to keep the first scan's
  // order rather than re-derive it (which could shuffle between steps).
  std::vector<ScannedFile> files = {
      make_file("c.png", 2), make_file("a.png", 0), make_file("b.png", 1),
  };
  const auto sorted = sort_scanned_files(ScanPolicy::kGeneralFilesystemOrder, files);
  const auto names = names_of(sorted);
  CHECK_EQ(names[0], std::string("a.png"));
  CHECK_EQ(names[1], std::string("b.png"));
  CHECK_EQ(names[2], std::string("c.png"));
}

TEST_CASE("sort by name is natural and stable") {
  std::vector<ScannedFile> files = {
      make_file("p10.png", 0), make_file("p2.png", 1), make_file("p1.png", 2),
  };
  const auto ascending = sort_by_field(files, SortField::kName, false);
  const auto names = names_of(ascending);
  CHECK_EQ(names[0], std::string("p1.png"));
  CHECK_EQ(names[1], std::string("p2.png"));
  CHECK_EQ(names[2], std::string("p10.png"));

  const auto descending = sort_by_field(files, SortField::kName, true);
  const auto reversed = names_of(descending);
  CHECK_EQ(reversed[0], std::string("p10.png"));
  CHECK_EQ(reversed[2], std::string("p1.png"));
}

TEST_CASE("sort by modification time and size") {
  std::vector<ScannedFile> files = {
      make_file("new.png", 0, 10, 3000),
      make_file("old.png", 1, 30, 1000),
      make_file("mid.png", 2, 20, 2000),
  };
  const auto by_mtime = names_of(sort_by_field(files, SortField::kModified, false));
  CHECK_EQ(by_mtime[0], std::string("old.png"));
  CHECK_EQ(by_mtime[2], std::string("new.png"));

  const auto by_size = names_of(sort_by_field(files, SortField::kSize, false));
  CHECK_EQ(by_size[0], std::string("new.png"));
  CHECK_EQ(by_size[2], std::string("old.png"));

  const auto by_created = names_of(sort_by_field(
      {make_file("a.png", 0, 0, 0, 500), make_file("b.png", 1, 0, 0, 100)},
      SortField::kCreated, false));
  CHECK_EQ(by_created[0], std::string("b.png"));
}

TEST_CASE("sort by type uses the lowercased extension") {
  std::vector<ScannedFile> files = {
      make_file("a.png", 0), make_file("b.jpg", 1), make_file("c.bmp", 2),
  };
  const auto names = names_of(sort_by_field(files, SortField::kType, false));
  CHECK_EQ(names[0], std::string("c.bmp"));
  CHECK_EQ(names[1], std::string("b.jpg"));
  CHECK_EQ(names[2], std::string("a.png"));
}

TEST_CASE("equal keys keep their relative order in both directions") {
  // Python's list.sort(reverse=True) is stable, so reversing must not reorder
  // equal elements.  A comparator-based implementation that sorts with an inverted
  // comparator on unstable sort would break this.
  std::vector<ScannedFile> files = {
      make_file("first.png", 0, 100, 5000),
      make_file("second.png", 1, 100, 5000),
      make_file("third.png", 2, 100, 5000),
  };
  const auto ascending = names_of(sort_by_field(files, SortField::kSize, false));
  CHECK_EQ(ascending[0], std::string("first.png"));
  CHECK_EQ(ascending[1], std::string("second.png"));
  CHECK_EQ(ascending[2], std::string("third.png"));

  const auto descending = names_of(sort_by_field(files, SortField::kSize, true));
  CHECK_EQ(descending[0], std::string("first.png"));
  CHECK_EQ(descending[1], std::string("second.png"));
  CHECK_EQ(descending[2], std::string("third.png"));
}

TEST_CASE("the final tidy scans directories whose name contains temp, casefolded") {
  // Legacy: `"temp" in p.name.casefold()`
  CHECK(is_temp_candidate("拼贴temp"));
  CHECK(is_temp_candidate("分割temp"));
  CHECK(is_temp_candidate("TEMP"));
  CHECK(is_temp_candidate("MyTempFolder"));
  CHECK(is_temp_candidate("图片选取temp"));
  CHECK(!is_temp_candidate("原文件"));
  CHECK(!is_temp_candidate("final"));
  CHECK(!is_temp_candidate(""));
}

TEST_CASE("policy names are stable identifiers") {
  CHECK_EQ(std::string(ccs::core::scan_policy_name(ScanPolicy::kGeneralNatural)),
           std::string("general_natural"));
  CHECK_EQ(std::string(ccs::core::scan_policy_name(ScanPolicy::kImageSelector)),
           std::string("image_selector"));
  CHECK_EQ(std::string(ccs::core::scan_policy_name(ScanPolicy::kGeneralFilesystemOrder)),
           std::string("general_filesystem_order"));
}

TEST_CASE("extension lists are exposed for the UI") {
  const auto general = ccs::core::scan_extensions(ScanPolicy::kGeneralNatural);
  const auto selector = ccs::core::scan_extensions(ScanPolicy::kImageSelector);
  CHECK_EQ(general.size(), std::size_t{7});
  CHECK_EQ(selector.size(), std::size_t{7});
  // They are genuinely different sets, not the same list twice.
  CHECK(std::find(general.begin(), general.end(), ".tif") != general.end());
  CHECK(std::find(selector.begin(), selector.end(), ".tif") == selector.end());
  CHECK(std::find(selector.begin(), selector.end(), ".gif") != selector.end());
  CHECK(std::find(general.begin(), general.end(), ".gif") == general.end());
}

CCS_TEST_MAIN()

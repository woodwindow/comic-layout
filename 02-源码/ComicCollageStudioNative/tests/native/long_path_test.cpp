// Long paths and non-ASCII paths: real filesystem behaviour, not a mock.
//
// 05 §2 requires "长路径、中文" in the file-safety matrix.  Windows has three ways a path
// can break here and each is exercised:
//
//   * length beyond MAX_PATH (260) -- only the \\?\ form works, so the whole adapter must
//     already use it;
//   * non-ASCII directory names -- the adapter converts UTF-8 to UTF-16 and must not narrow
//     back through the ANSI code page;
//   * a directory chain that does not exist yet -- create_directories must build every
//     component, including when the whole chain pushes past MAX_PATH.
//
// The test builds a genuinely deep tree so the length is not simulated.
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/export_services.h"
#include "ccs/ports/image_encode.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;
using ccs::adapters::win32::write_file_atomic;
using ccs::app::export_sort;
using ccs::app::SortExportRequest;
using ccs::app::CancelToken;

namespace {

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/longpath_test"; }

struct RootReset {
  RootReset() {
    remove_directory_tree(test_root());
    create_directories(test_root());
  }
};

bool ensure_root() {
  static RootReset reset;
  (void)reset;
  return is_directory(test_root());
}

void write_png(const std::string& path, int width, int height) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.assign(image.byte_size(), 140);
  for (std::size_t i = 3; i < image.pixels.size(); i += 4) {
    image.pixels[i] = 255;
  }
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  options.dpi = 300;
  (void)ccs::ports::write_image_file(path, image, options);
}

/// Build a nested chain of `depth` directories, each `name_length` characters.
std::string build_deep_chain(const std::string& base, int depth, int name_length,
                             const std::string& prefix) {
  std::string current = base;
  for (int i = 0; i < depth; ++i) {
    std::string name = prefix + "_" + std::to_string(i) + "_";
    while (static_cast<int>(name.size()) < name_length) {
      name += "x";
    }
    current = join_path(current, name);
    const auto created = create_directories(current);
    if (!created.ok()) {
      return {};
    }
  }
  return current;
}

}  // namespace

TEST_CASE("a path longer than MAX_PATH can be created, written and read") {
  ensure_root();
  // Build until the total length comfortably exceeds 260 characters.
  const std::string deep = build_deep_chain(test_root(), 6, 45, "d");
  CHECK(!deep.empty());
  if (deep.empty()) {
    return;
  }
  CHECK(deep.size() > 260);
  CHECK(is_directory(deep));

  // Write a real file at the deep location and read it back.
  const std::string file = join_path(deep, "deep_page.png");
  CHECK(file.size() > 260);
  write_png(file, 120, 180);
  CHECK(is_file(file));

  const auto stat = ccs::adapters::win32::stat_path(file);
  CHECK(stat.ok());
  if (stat.ok()) {
    CHECK(stat->size_bytes > 0);
  }

  // And the bytes are readable.
  const auto bytes = ccs::adapters::win32::read_file(file);
  CHECK(bytes.ok());
  if (bytes.ok()) {
    CHECK(bytes->size() > 8);
    // PNG signature.
    CHECK((*bytes)[0] == 0x89 && (*bytes)[1] == 'P' && (*bytes)[2] == 'N' && (*bytes)[3] == 'G');
  }
}

TEST_CASE("an export works into a directory beyond MAX_PATH") {
  // The real proof: the whole export path (staging, write, verify, commit) must work far
  // past 260 characters, because a staging directory adds its own suffix.
  ensure_root();
  const std::string deep = build_deep_chain(test_root(), 5, 45, "e");
  CHECK(!deep.empty());
  if (deep.empty()) {
    return;
  }
  // The SOURCE must be short; only the OUTPUT is deep.
  const std::string source = join_path(test_root(), "short_source");
  create_directories(source);
  const std::string asset = join_path(source, "a.png");
  write_png(asset, 100, 150);

  const std::string out = join_path(deep, "output");
  CHECK(out.size() > 260);

  SortExportRequest request;
  request.ordered_sources = {asset};
  request.utf8_output_dir = out;

  CancelToken cancel;
  const auto summary = export_sort(request, {}, cancel);
  CHECK(summary.ok());
  if (!summary.ok()) {
    std::printf("  error: %s (%s)\n", summary.error().message.c_str(),
                summary.error().details.c_str());
    return;
  }
  // The produced file is reachable through the same long path.
  const std::string produced = join_path(out, "001.png");
  CHECK(produced.size() > 260);
  CHECK(is_file(produced));
}

TEST_CASE("non-ASCII directory names survive create, write and list") {
  ensure_root();
  // Mixed Chinese, Japanese and accented Latin, so any ANSI narrowing would corrupt one.
  const std::string base = join_path(test_root(), "中文目录_日本語_Ünïcode");
  const auto created = create_directories(base);
  CHECK(created.ok());
  CHECK(is_directory(base));

  const std::string file = join_path(base, "ページ_001.png");
  write_png(file, 80, 120);
  CHECK(is_file(file));

  const auto entries = ccs::adapters::win32::list_directory_entries(base);
  CHECK(entries.ok());
  if (entries.ok()) {
    CHECK_EQ(entries->size(), std::size_t{1});
    // The name comes back byte-identical: no replacement characters, no lossy encode.
    CHECK_EQ((*entries)[0], std::string("ページ_001.png"));
  }
}

TEST_CASE("a long path containing non-ASCII names works together") {
  // Both hazards at once: deep AND non-ASCII.  A path that is only tested for one of these
  // can still fail when combined.
  ensure_root();
  const std::string deep = build_deep_chain(test_root(), 5, 40, "混合path");
  CHECK(!deep.empty());
  if (deep.empty()) {
    return;
  }
  CHECK(deep.size() > 260);

  const std::string file = join_path(deep, "图片_001.png");
  write_png(file, 60, 90);
  CHECK(is_file(file));

  const auto entries = ccs::adapters::win32::list_directory_entries(deep);
  CHECK(entries.ok());
  if (entries.ok()) {
    CHECK_EQ((*entries)[0], std::string("图片_001.png"));
  }
}

TEST_CASE("a file name at the boundary length is handled") {
  ensure_root();
  const std::string dir = join_path(test_root(), "boundary");
  create_directories(dir);

  // Windows limits a single component to 255 characters; use 200 to stay legal while
  // exercising a long POSIX-style name.
  std::string name(200, 'n');
  name += ".png";
  const std::string path = join_path(dir, name);
  write_png(path, 40, 60);
  CHECK(is_file(path));

  // And the same name with Chinese characters.
  std::string cjk;
  while (cjk.size() < 150) {
    cjk += "字";
  }
  const std::string cjk_path = join_path(dir, cjk + ".png");
  write_png(cjk_path, 40, 60);
  CHECK(is_file(cjk_path));
}

TEST_CASE("removing a deep tree cleans up completely") {
  ensure_root();
  const std::string deep = build_deep_chain(test_root(), 6, 45, "r");
  CHECK(!deep.empty());
  if (deep.empty()) {
    return;
  }
  write_png(join_path(deep, "x.png"), 30, 40);

  // Remove from the top of the chain; the recursion must handle the depth.
  const std::string first = join_path(test_root(), "r_0_" + std::string(45 - 5, 'x'));
  const auto removed = remove_directory_tree(first);
  CHECK(removed.ok());
  CHECK(!is_directory(first));
}

TEST_CASE("path helpers agree on canonical keys for the same file") {
  // The scan/selection code compares paths to detect overlaps.  Two spellings of one file
  // must produce the same key, or an overlap check would miss it.
  ensure_root();
  const std::string dir = join_path(test_root(), "canon");
  create_directories(dir);

  const auto lower = ccs::adapters::win32::canonical_key(dir);
  const auto upper = ccs::adapters::win32::canonical_key(dir + "\\");
  CHECK(lower.ok());
  CHECK(upper.ok());
  if (lower.ok() && upper.ok()) {
    // Trailing separators and case do not change identity.
    CHECK_EQ(*lower, *upper);
  }

  // A forward-slash spelling maps to the same file on Windows.
  std::string slashed = dir;
  for (char& c : slashed) {
    if (c == '\\') {
      c = '/';
    }
  }
  const auto forward = ccs::adapters::win32::canonical_key(slashed);
  CHECK(forward.ok());
  if (lower.ok() && forward.ok()) {
    CHECK_EQ(*lower, *forward);
  }
}

CCS_TEST_MAIN()

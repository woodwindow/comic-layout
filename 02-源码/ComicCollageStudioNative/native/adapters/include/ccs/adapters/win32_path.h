// Win32 path and file helpers.
//
// Windows path handling is where the legacy program's `os.path` assumptions break:
// long paths, reparse points, case-insensitive comparison, and UTF-8 versus the ANSI
// code page.  Everything here works in UTF-8 at the API boundary and converts to
// UTF-16 internally so no path is ever narrowed.
#ifndef CCS_ADAPTERS_WIN32_PATH_H_
#define CCS_ADAPTERS_WIN32_PATH_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ccs/core/result.h"

namespace ccs::adapters::win32 {

// UTF-8 <-> UTF-16.  Invalid UTF-8 is rejected rather than replaced, because a
// repaired path would silently point at a different file.
[[nodiscard]] core::Result<std::wstring> to_wide(std::string_view utf8);
[[nodiscard]] std::string to_utf8(std::wstring_view wide);

// Join two UTF-8 path fragments with a separator if needed.
[[nodiscard]] std::string join_path(std::string_view base, std::string_view leaf);

// File name component only.
[[nodiscard]] std::string file_name(std::string_view path);

// Stem (name without the final extension) and extension (including the dot).
[[nodiscard]] std::string file_stem(std::string_view path);
[[nodiscard]] std::string file_extension(std::string_view path);

// Parent directory, or empty when there is none.
[[nodiscard]] std::string parent_path(std::string_view path);

// Longest path the process can address.  Windows 10 1607+ with the manifest and
// registry opt-in allows >260, but every API still needs the \\?\ prefix for it.
[[nodiscard]] std::wstring to_extended_length(const std::wstring& absolute);

// Absolute, normalised form with `..` and `.` resolved.  Fails if the path does not
// exist, unless allow_missing is set, in which case the existing prefix is resolved.
[[nodiscard]] core::Result<std::string> absolute_path(const std::string& utf8_path,
                                                     bool allow_missing = false);

// Canonical form used for equality: absolute, resolved, case-folded for comparison.
// Two paths that name the same file must produce the same key even with different
// case or separators.
[[nodiscard]] core::Result<std::string> canonical_key(const std::string& utf8_path);

// True when `child` is `parent` or lies beneath it, comparing canonically.
[[nodiscard]] core::Result<bool> is_same_or_under(const std::string& utf8_child,
                                                 const std::string& utf8_parent);

[[nodiscard]] bool exists(const std::string& utf8_path);
[[nodiscard]] bool is_directory(const std::string& utf8_path);
[[nodiscard]] bool is_file(const std::string& utf8_path);

struct FileStat {
  std::uint64_t size_bytes = 0;
  // 100 ns ticks since 1601-01-01, matching FILETIME, so the legacy date sorts can
  // be reproduced exactly.
  std::int64_t modified_ticks = 0;
  std::int64_t created_ticks = 0;
  bool is_directory = false;
};

[[nodiscard]] core::Result<FileStat> stat_path(const std::string& utf8_path);

// Create a directory and all parents.
[[nodiscard]] core::Result<void> create_directories(const std::string& utf8_path);

// Free bytes available to the calling user on the volume holding `utf8_path`.
[[nodiscard]] core::Result<std::uint64_t> available_bytes(const std::string& utf8_path);

// True when the volume identifier of two paths matches, which decides whether a
// commit can be a rename or must be a copy+verify.
[[nodiscard]] core::Result<bool> same_volume(const std::string& utf8_a, const std::string& utf8_b);

// Whether the file or directory is writable by the current token, tested by actually
// attempting a probe rather than by reading an ACL (ACLs lie about inherited deny).
[[nodiscard]] bool is_writable(const std::string& utf8_path);

// Write a file atomically: same-directory temp file, flush, then replace.
[[nodiscard]] core::Result<void> write_file_atomic(const std::string& utf8_path,
                                                   const std::vector<std::uint8_t>& bytes);

[[nodiscard]] core::Result<std::vector<std::uint8_t>> read_file(const std::string& utf8_path);

[[nodiscard]] core::Result<void> remove_file(const std::string& utf8_path);

// Remove a directory tree.  Only ever called on staging/backup areas this
// application created; there is deliberately no "delete an arbitrary user folder"
// helper in this header.
[[nodiscard]] core::Result<void> remove_directory_tree(const std::string& utf8_path);

[[nodiscard]] core::Result<void> rename_path(const std::string& utf8_from,
                                             const std::string& utf8_to);

// Copy a file, then verify size and content hash before reporting success.
[[nodiscard]] core::Result<void> copy_file_verified(const std::string& utf8_from,
                                                    const std::string& utf8_to);

// Recursively copy a directory tree and verify every file that was written.
//
// This exists because `rename_path` only works within one volume: a cross-volume move fails
// with ERROR_NOT_SAME_DEVICE, and the previous fallback called copy_file_verified on the
// DIRECTORY, which is a single-file CopyFileExW that cannot copy a directory at all. The
// result was that cross-volume tidy silently failed for every item.
//
// The order matters for the caller's recovery story: everything is copied and verified
// FIRST, and only the caller removes the source afterwards. So a failure at any point
// leaves the source intact and a partial target that the caller reports as such.
//
// Reparse points inside the tree are NOT followed; they are reported as an error rather
// than silently copied as their target, which would duplicate data outside the source.
[[nodiscard]] core::Result<void> copy_directory_verified(const std::string& utf8_from,
                                                         const std::string& utf8_to);

// Total bytes and file count under a directory, for a progress estimate.
struct TreeMeasure {
  std::uint64_t total_bytes = 0;
  std::uint64_t file_count = 0;
  std::uint64_t directory_count = 0;
};
[[nodiscard]] core::Result<TreeMeasure> measure_tree(const std::string& utf8_path);

// Lowercase hex SHA-256 of a file, used for manifest verification.
[[nodiscard]] core::Result<std::string> file_sha256(const std::string& utf8_path);

// Enumerate one directory level, returning file/directory names (not full paths).\n// Used by the scan layer and by the output commit, which must never recurse into an\n// existing output directory.\n[[nodiscard]] core::Result<std::vector<std::string>> list_directory_entries(const std::string& utf8_path);\n\n// Enumerate one directory level, returning entry names (not full paths).
//
// Used by the scan layer and by the output commit, which must never recurse into an
// existing output directory.  Reparse-point entries are returned as names; the caller
// decides whether to follow them.
[[nodiscard]] core::Result<std::vector<std::string>> list_directory_entries(
    const std::string& utf8_path);

// True when the path is a reparse point (symlink, junction, mount point).  The docs
// require reparse points to be handled explicitly rather than followed blindly.
[[nodiscard]] core::Result<bool> is_reparse_point(const std::string& utf8_path);

}  // namespace ccs::adapters::win32

#endif  // CCS_ADAPTERS_WIN32_PATH_H_

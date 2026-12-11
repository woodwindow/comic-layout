// Windows-safe file helpers for the tests.
//
// The repository path contains non-ASCII characters ("10-PS命名重构/02-源码"), and
// a narrow std::ifstream path is interpreted with the ANSI code page on Windows,
// so opening a UTF-8 path fails even when the file exists.  Everything that
// touches the filesystem here goes through std::filesystem::path built from UTF-8,
// and file streams are opened with the wide path (an MSVC extension) so the test
// works regardless of the active code page.
#ifndef CCS_TEST_FS_H_
#define CCS_TEST_FS_H_

#include <filesystem>
#include <fstream>
#include <string>

namespace ccs::test {

// UTF-8 bytes -> filesystem path (wide on Windows).
inline std::filesystem::path utf8_path(const std::string& utf8) {
  return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

// Open a UTF-8 path for reading.  Returns a closed stream when the file is
// missing; callers check is_open()/good().
inline std::ifstream open_utf8_ifstream(const std::string& utf8,
                                        std::ios::openmode mode = std::ios::in) {
  std::ifstream stream;
  stream.open(utf8_path(utf8), mode);
  return stream;
}

inline bool utf8_file_exists(const std::string& utf8) {
  std::error_code ec;
  return std::filesystem::is_regular_file(utf8_path(utf8), ec);
}

}  // namespace ccs::test

#endif  // CCS_TEST_FS_H_

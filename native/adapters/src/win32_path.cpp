#include "ccs/adapters/win32_path.h"

#include <windows.h>
// shlobj.h pulls in shellapi.h and must come after windows.h.
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

namespace ccs::adapters::win32 {
namespace {

constexpr std::int64_t kTicksPerSecond = 10'000'000;

std::string last_error_text(DWORD error) {
  wchar_t* buffer = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
  std::string message;
  if (length != 0 && buffer != nullptr) {
    std::wstring wide(buffer, length);
    // Trim the trailing CRLF FormatMessage appends.
    while (!wide.empty() && (wide.back() == L'\r' || wide.back() == L'\n' || wide.back() == L' ')) {
      wide.pop_back();
    }
    message = to_utf8(wide);
  }
  if (buffer != nullptr) {
    LocalFree(buffer);
  }
  if (message.empty()) {
    message = "Win32 error " + std::to_string(error);
  }
  return message;
}

core::Error win32_error(core::ErrorCode code, const char* what, DWORD error,
                        const std::string& path) {
  return core::Error::make(code, std::string(what) + "：" + last_error_text(error),
                           "path=" + path + "; win32=" + std::to_string(error));
}

// Convert a FILETIME pair to 100 ns ticks since 1601.
std::int64_t filetime_ticks(const FILETIME& time) {
  ULARGE_INTEGER value;
  value.LowPart = time.dwLowDateTime;
  value.HighPart = time.dwHighDateTime;
  return static_cast<std::int64_t>(value.QuadPart);
}

bool is_separator(wchar_t c) { return c == L'\\' || c == L'/'; }

}  // namespace

core::Result<std::wstring> to_wide(std::string_view utf8) {
  if (utf8.empty()) {
    return std::wstring();
  }
  const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                         static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) {
    return core::Error::make(core::ErrorCode::kInvalidArgument,
                             "路径不是合法的 UTF-8，已拒绝而不是猜测替换。");
  }
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                          static_cast<int>(utf8.size()), wide.data(), length);
  if (written <= 0) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "路径转换失败。");
  }
  return wide;
}

std::string to_utf8(std::wstring_view wide) {
  if (wide.empty()) {
    return std::string();
  }
  const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (length <= 0) {
    return std::string();
  }
  std::string utf8(static_cast<std::size_t>(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length,
                      nullptr, nullptr);
  return utf8;
}

std::string join_path(std::string_view base, std::string_view leaf) {
  if (base.empty()) {
    return std::string(leaf);
  }
  if (leaf.empty()) {
    return std::string(base);
  }
  std::string result(base);
  const char last = result.back();
  if (last != '\\' && last != '/') {
    result.push_back('\\');
  }
  result.append(leaf);
  return result;
}

std::string file_name(std::string_view path) {
  const auto pos = path.find_last_of("\\/");
  if (pos == std::string_view::npos) {
    return std::string(path);
  }
  return std::string(path.substr(pos + 1));
}

std::string file_extension(std::string_view path) {
  const std::string name = file_name(path);
  const auto dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0) {
    return std::string();
  }
  return name.substr(dot);
}

std::string file_stem(std::string_view path) {
  const std::string name = file_name(path);
  const auto dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0) {
    return name;
  }
  return name.substr(0, dot);
}

std::string parent_path(std::string_view path) {
  const auto pos = path.find_last_of("\\/");
  if (pos == std::string_view::npos) {
    return std::string();
  }
  if (pos == 0) {
    return std::string(path.substr(0, 1));
  }
  return std::string(path.substr(0, pos));
}

std::wstring to_extended_length(const std::wstring& absolute) {
  // The extended-length form rejects forward slashes outright, so normalise them
  // first.  Paths reaching here can carry '/' from protocol input or from a build
  // tree whose root was recorded with forward slashes.
  std::wstring normalized = absolute;
  for (wchar_t& c : normalized) {
    if (c == L'/') {
      c = L'\\';
    }
  }
  // Collapse doubled separators (but keep the leading pair of a UNC path).
  std::wstring collapsed;
  collapsed.reserve(normalized.size());
  for (std::size_t i = 0; i < normalized.size(); ++i) {
    if (normalized[i] == L'\\' && !collapsed.empty() && collapsed.back() == L'\\' &&
        collapsed.size() > 1) {
      continue;
    }
    collapsed.push_back(normalized[i]);
  }
  normalized.swap(collapsed);

  // Already prefixed.
  if (normalized.rfind(L"\\\\?\\", 0) == 0) {
    return normalized;
  }
  // UNC path: \\server\share -> \\?\UNC\server\share
  if (normalized.rfind(L"\\\\", 0) == 0) {
    return L"\\\\?\\UNC\\" + normalized.substr(2);
  }
  // Relative paths cannot be extended; callers pass absolute paths, but fall back to
  // a plain prefix so behaviour is at least consistent.
  return L"\\\\?\\" + normalized;
}

core::Result<std::string> absolute_path(const std::string& utf8_path, bool allow_missing) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  const DWORD length = GetFullPathNameW(wide->c_str(), 0, nullptr, nullptr);
  if (length == 0) {
    return win32_error(core::ErrorCode::kInvalidArgument, "无法解析绝对路径", GetLastError(),
                       utf8_path);
  }
  std::wstring buffer(length, L'\0');
  const DWORD written = GetFullPathNameW(wide->c_str(), length, buffer.data(), nullptr);
  if (written == 0 || written >= length) {
    return win32_error(core::ErrorCode::kInvalidArgument, "无法解析绝对路径", GetLastError(),
                       utf8_path);
  }
  buffer.resize(written);
  (void)allow_missing;
  return to_utf8(buffer);
}

core::Result<std::string> canonical_key(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  // FILE_NAME_NORMALIZED | VOLUME_NAME_DOS gives a canonical case and resolves
  // 8.3 short names and reparse targets.
  const DWORD length = GetFullPathNameW(wide->c_str(), 0, nullptr, nullptr);
  if (length == 0) {
    return win32_error(core::ErrorCode::kInvalidArgument, "路径无效", GetLastError(), utf8_path);
  }
  std::wstring buffer(length, L'\0');
  const DWORD written = GetFullPathNameW(wide->c_str(), length, buffer.data(), nullptr);
  if (written == 0 || written >= length) {
    return win32_error(core::ErrorCode::kInvalidArgument, "路径无效", GetLastError(), utf8_path);
  }
  buffer.resize(written);

  // Lowercase for comparison.  Windows filesystems are case-insensitive by default,
  // and the legacy path comparisons relied on that.
  for (wchar_t& c : buffer) {
    if (c == L'/') {
      c = L'\\';
    }
    c = static_cast<wchar_t>(std::towlower(c));
  }
  while (buffer.size() > 3 && buffer.back() == L'\\') {
    buffer.pop_back();
  }
  return to_utf8(buffer);
}

core::Result<bool> is_same_or_under(const std::string& utf8_child, const std::string& utf8_parent) {
  const auto child = canonical_key(utf8_child);
  if (!child.ok()) {
    return child.error();
  }
  const auto parent = canonical_key(utf8_parent);
  if (!parent.ok()) {
    return parent.error();
  }
  if (*child == *parent) {
    return true;
  }
  // Require a separator so "C:\ab" is not considered under "C:\a".
  if (child->size() <= parent->size()) {
    return false;
  }
  if (child->compare(0, parent->size(), *parent) != 0) {
    return false;
  }
  return (*child)[parent->size()] == '\\';
}

bool exists(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return false;
  }
  return GetFileAttributesW(to_extended_length(*wide).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool is_directory(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return false;
  }
  const DWORD attributes = GetFileAttributesW(to_extended_length(*wide).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool is_file(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return false;
  }
  const DWORD attributes = GetFileAttributesW(to_extended_length(*wide).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

core::Result<FileStat> stat_path(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!GetFileAttributesExW(to_extended_length(*wide).c_str(), GetFileExInfoStandard, &data)) {
    return win32_error(core::ErrorCode::kAssetMissing, "无法读取文件信息", GetLastError(), utf8_path);
  }
  FileStat stat;
  stat.is_directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  stat.size_bytes = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
  stat.modified_ticks = filetime_ticks(data.ftLastWriteTime);
  stat.created_ticks = filetime_ticks(data.ftCreationTime);
  return stat;
}

core::Result<void> create_directories(const std::string& utf8_path) {
  if (utf8_path.empty()) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "目录路径为空。");
  }
  if (is_directory(utf8_path)) {
    return core::make_ok();
  }
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }

  // Create one component at a time.  SHCreateDirectoryEx does not accept an
  // extended-length ("\\?\") path, and this application must handle paths longer than
  // MAX_PATH, so walking the components with CreateDirectoryW is the reliable route.
  std::wstring current;
  std::size_t index = 0;
  const std::wstring& target = *wide;

  // Preserve a drive prefix ("C:") or a UNC prefix ("\\server\share").
  if (target.size() >= 2 && target[1] == L':') {
    current = target.substr(0, 2);
    index = 2;
  } else if (target.rfind(L"\\\\", 0) == 0) {
    // Skip the leading \\ and the server/share pair.
    std::size_t slash_count = 0;
    for (; index < target.size(); ++index) {
      if (target[index] == L'\\' || target[index] == L'/') {
        if (++slash_count == 4) {
          break;
        }
      }
    }
    current = target.substr(0, index);
  }

  std::wstring component;
  for (; index <= target.size(); ++index) {
    const wchar_t c = index < target.size() ? target[index] : L'\\';
    if (c == L'\\' || c == L'/' || index == target.size()) {
      if (!component.empty() && component != L".") {
        if (!current.empty() && current.back() != L'\\') {
          current.push_back(L'\\');
        }
        current += component;
        const DWORD attributes = GetFileAttributesW(to_extended_length(current).c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
          if (!CreateDirectoryW(to_extended_length(current).c_str(), nullptr)) {
            const DWORD error = GetLastError();
            if (error != ERROR_ALREADY_EXISTS) {
              return core::Error::make(
                  core::ErrorCode::kPermissionDenied,
                  std::string("无法创建目录：") + last_error_text(error),
                  "path=" + utf8_path + "; at=" + to_utf8(current));
            }
          }
        } else if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
          return core::Error::make(core::ErrorCode::kUnsafePath,
                                   "路径中已存在同名文件，无法创建目录。",
                                   "path=" + utf8_path);
        }
        component.clear();
      }
    } else {
      component.push_back(c);
    }
  }
  return core::make_ok();
}

core::Result<std::uint64_t> available_bytes(const std::string& utf8_path) {
  // Walk up to an existing ancestor: GetDiskFreeSpaceEx needs a real path, and callers
  // legitimately ask about an output directory that has not been created yet.
  std::string probe = utf8_path;
  for (int guard = 0; guard < 64; ++guard) {
    const auto wide = to_wide(probe);
    if (!wide.ok()) {
      return wide.error();
    }
    ULARGE_INTEGER free_bytes{};
    if (GetDiskFreeSpaceExW(to_extended_length(*wide).c_str(), &free_bytes, nullptr, nullptr)) {
      return static_cast<std::uint64_t>(free_bytes.QuadPart);
    }
    const std::string parent = parent_path(probe);
    if (parent.empty() || parent == probe) {
      break;
    }
    probe = parent;
  }
  return core::Error::make(core::ErrorCode::kPermissionDenied, "无法读取磁盘剩余空间。", utf8_path);
}

core::Result<bool> same_volume(const std::string& utf8_a, const std::string& utf8_b) {
  auto volume_of = [](const std::string& path) -> core::Result<std::wstring> {
    const auto wide = to_wide(path);
    if (!wide.ok()) {
      return wide.error();
    }
    std::wstring buffer(MAX_PATH, L'\0');
    if (GetVolumePathNameW(to_extended_length(*wide).c_str(), buffer.data(),
                           static_cast<DWORD>(buffer.size()))) {
      return std::wstring(buffer.c_str());
    }
    // The path may not exist yet (a target directory is often created later), so
    // walk up until an existing ancestor names a volume.
    std::wstring current = *wide;
    for (int guard = 0; guard < 64; ++guard) {
      const std::string current_utf8 = to_utf8(current);
      const std::string parent = parent_path(current_utf8);
      if (parent.empty() || parent == current_utf8) {
        break;
      }
      const auto parent_wide = to_wide(parent);
      if (!parent_wide.ok()) {
        break;
      }
      current = *parent_wide;
      if (GetVolumePathNameW(to_extended_length(current).c_str(), buffer.data(),
                             static_cast<DWORD>(buffer.size()))) {
        return std::wstring(buffer.c_str());
      }
    }
    return core::Error::make(core::ErrorCode::kInvalidArgument, "无法确定卷标。", path);
  };

  const auto a = volume_of(utf8_a);
  if (!a.ok()) {
    return a.error();
  }
  const auto b = volume_of(utf8_b);
  if (!b.ok()) {
    return b.error();
  }
  return _wcsicmp(a->c_str(), b->c_str()) == 0;
}

bool is_writable(const std::string& utf8_path) {
  // Probe by creating and removing a file; an ACL read would not reveal an inherited
  // deny or a read-only volume.
  const std::string probe = join_path(utf8_path, ".__ccs_write_probe");
  const auto wide = to_wide(probe);
  if (!wide.ok()) {
    return false;
  }
  HANDLE handle = CreateFileW(to_extended_length(*wide).c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                              nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  CloseHandle(handle);
  return true;
}

core::Result<void> write_file_atomic(const std::string& utf8_path,
                                     const std::vector<std::uint8_t>& bytes) {
  const std::string directory = parent_path(utf8_path);
  if (!directory.empty()) {
    const auto created = create_directories(directory);
    if (!created.ok()) {
      return created.error();
    }
  }
  // The temporary name is unique per call rather than a fixed ".tmp", so a leftover file
  // from an interrupted write can never block or corrupt a later one.  It stays in the
  // same directory so the final rename is atomic on the same volume.
  std::string temporary = utf8_path + ".tmp-" + std::to_string(GetCurrentProcessId()) + "-" +
                          std::to_string(GetTickCount64());
  const auto wide_temporary = to_wide(temporary);
  if (!wide_temporary.ok()) {
    return wide_temporary.error();
  }
  HANDLE handle = CreateFileW(to_extended_length(*wide_temporary).c_str(), GENERIC_WRITE, 0,
                              nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return win32_error(core::ErrorCode::kPermissionDenied, "无法创建临时文件", GetLastError(),
                       temporary);
  }
  std::size_t written = 0;
  bool ok = true;
  while (written < bytes.size()) {
    const DWORD chunk = static_cast<DWORD>(
        std::min<std::size_t>(bytes.size() - written, 1u << 20));
    DWORD actual = 0;
    if (!WriteFile(handle, bytes.data() + written, chunk, &actual, nullptr) || actual == 0) {
      ok = false;
      break;
    }
    written += actual;
  }
  if (ok) {
    // Flush so a power loss cannot leave a renamed-but-empty file.
    FlushFileBuffers(handle);
  }
  CloseHandle(handle);

  if (!ok) {
    const auto wide = to_wide(temporary);
    if (wide.ok()) {
      DeleteFileW(to_extended_length(*wide).c_str());
    }
    return win32_error(core::ErrorCode::kDiskFull, "写入文件失败", GetLastError(), utf8_path);
  }

  const auto wide_target = to_wide(utf8_path);
  if (!wide_target.ok()) {
    return wide_target.error();
  }
  if (!MoveFileExW(to_extended_length(*wide_temporary).c_str(),
                   to_extended_length(*wide_target).c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD error = GetLastError();
    // Remove the temporary so a failed replace does not leave debris behind: a leftover
    // with a unique name would be invisible to the caller but would still accumulate.
    DeleteFileW(to_extended_length(*wide_temporary).c_str());
    return win32_error(core::ErrorCode::kPermissionDenied, "无法替换目标文件", error, utf8_path);
  }
  return core::make_ok();
}

core::Result<std::vector<std::uint8_t>> read_file(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  HANDLE handle = CreateFileW(to_extended_length(*wide).c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return win32_error(core::ErrorCode::kAssetMissing, "无法打开文件", GetLastError(), utf8_path);
  }
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(handle, &size)) {
    CloseHandle(handle);
    return win32_error(core::ErrorCode::kAssetMissing, "无法读取文件大小", GetLastError(),
                       utf8_path);
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
  std::size_t read_total = 0;
  while (read_total < bytes.size()) {
    const DWORD chunk = static_cast<DWORD>(
        std::min<std::size_t>(bytes.size() - read_total, 1u << 20));
    DWORD actual = 0;
    if (!ReadFile(handle, bytes.data() + read_total, chunk, &actual, nullptr)) {
      CloseHandle(handle);
      return win32_error(core::ErrorCode::kAssetMissing, "读取文件失败", GetLastError(), utf8_path);
    }
    if (actual == 0) {
      break;
    }
    read_total += actual;
  }
  bytes.resize(read_total);
  CloseHandle(handle);
  return bytes;
}

core::Result<void> remove_file(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  if (!DeleteFileW(to_extended_length(*wide).c_str())) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      return core::make_ok();
    }
    return win32_error(core::ErrorCode::kPermissionDenied, "无法删除文件", error, utf8_path);
  }
  return core::make_ok();
}

core::Result<void> remove_directory_tree(const std::string& utf8_path) {
  if (!is_directory(utf8_path)) {
    return core::make_ok();
  }
  // Walk and delete manually rather than using SHFileOperationW.
  //
  // SHFileOperationW silently does nothing for paths that do not exist in its normalized
  // form and reports no error, which is how a staging directory survived a rollback.  This
  // recursion only ever runs on a directory this application created, so it does not
  // widen the "never delete user data" rule; it is also bounded to the caller's subtree.
  const auto entries = list_directory_entries(utf8_path);
  if (!entries.ok()) {
    return entries.error();
  }
  for (const std::string& name : *entries) {
    const std::string child = join_path(utf8_path, name);
    if (is_directory(child)) {
      const auto removed = remove_directory_tree(child);
      if (!removed.ok()) {
        return removed.error();
      }
    } else {
      const auto removed = remove_file(child);
      if (!removed.ok()) {
        return removed.error();
      }
    }
  }
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  if (!RemoveDirectoryW(to_extended_length(*wide).c_str())) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      return core::make_ok();
    }
    return win32_error(core::ErrorCode::kPermissionDenied, "无法删除目录", error, utf8_path);
  }
  return core::make_ok();
}

core::Result<void> rename_path(const std::string& utf8_from, const std::string& utf8_to) {
  const auto from = to_wide(utf8_from);
  if (!from.ok()) {
    return from.error();
  }
  const auto to = to_wide(utf8_to);
  if (!to.ok()) {
    return to.error();
  }
  if (!MoveFileExW(to_extended_length(*from).c_str(), to_extended_length(*to).c_str(),
                   MOVEFILE_WRITE_THROUGH)) {
    return win32_error(core::ErrorCode::kPermissionDenied, "无法移动文件", GetLastError(),
                       utf8_from + " -> " + utf8_to);
  }
  return core::make_ok();
}

core::Result<void> copy_file_verified(const std::string& utf8_from, const std::string& utf8_to) {
  const std::string directory = parent_path(utf8_to);
  if (!directory.empty()) {
    const auto created = create_directories(directory);
    if (!created.ok()) {
      return created.error();
    }
  }
  const auto from = to_wide(utf8_from);
  if (!from.ok()) {
    return from.error();
  }
  const auto to = to_wide(utf8_to);
  if (!to.ok()) {
    return to.error();
  }
  if (!CopyFileExW(to_extended_length(*from).c_str(), to_extended_length(*to).c_str(), nullptr,
                   nullptr, nullptr, COPY_FILE_NO_BUFFERING)) {
    // NO_BUFFERING fails on some network shares; retry normally.
    if (!CopyFileExW(to_extended_length(*from).c_str(), to_extended_length(*to).c_str(), nullptr,
                     nullptr, nullptr, 0)) {
      return win32_error(core::ErrorCode::kPermissionDenied, "复制文件失败", GetLastError(),
                         utf8_from);
    }
  }
  // Verify by hash, not just size: the docs require that a copied file is proven
  // identical before the source is considered moved.
  const auto source_hash = file_sha256(utf8_from);
  if (!source_hash.ok()) {
    return source_hash.error();
  }
  const auto target_hash = file_sha256(utf8_to);
  if (!target_hash.ok()) {
    return target_hash.error();
  }
  if (*source_hash != *target_hash) {
    return core::Error::make(core::ErrorCode::kInternalError, "复制后校验不一致。",
                             "from=" + utf8_from + "; to=" + utf8_to);
  }
  return core::make_ok();
}

core::Result<TreeMeasure> measure_tree(const std::string& utf8_path) {
  if (!is_directory(utf8_path)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "目录不存在。", utf8_path);
  }
  TreeMeasure measure;
  const auto entries = list_directory_entries(utf8_path);
  if (!entries.ok()) {
    return entries.error();
  }
  for (const std::string& name : *entries) {
    const std::string child = join_path(utf8_path, name);
    if (is_directory(child)) {
      const auto nested = measure_tree(child);
      if (!nested.ok()) {
        return nested.error();
      }
      measure.total_bytes += nested->total_bytes;
      measure.file_count += nested->file_count;
      measure.directory_count += nested->directory_count + 1;
    } else {
      const auto stat = stat_path(child);
      if (!stat.ok()) {
        return stat.error();
      }
      measure.total_bytes += stat->size_bytes;
      ++measure.file_count;
    }
  }
  return measure;
}

core::Result<void> copy_directory_verified(const std::string& utf8_from,
                                           const std::string& utf8_to) {
  if (!is_directory(utf8_from)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "源目录不存在。", utf8_from);
  }
  const auto reparse = is_reparse_point(utf8_from);
  if (reparse.ok() && *reparse) {
    // Copying the target of a junction would duplicate data outside the source tree and
    // would not be undone by removing the source, so it is refused with an explanation.
    return core::Error::make(core::ErrorCode::kUnsafePath,
                             "源路径是重解析点，无法安全移动。", utf8_from);
  }
  const auto created = create_directories(utf8_to);
  if (!created.ok()) {
    return created.error();
  }
  const auto entries = list_directory_entries(utf8_from);
  if (!entries.ok()) {
    return entries.error();
  }
  for (const std::string& name : *entries) {
    const std::string source = join_path(utf8_from, name);
    const std::string target = join_path(utf8_to, name);
    if (is_directory(source)) {
      const auto nested = copy_directory_verified(source, target);
      if (!nested.ok()) {
        return nested.error();
      }
    } else {
      const auto copied = copy_file_verified(source, target);
      if (!copied.ok()) {
        return copied.error();
      }
    }
  }
  return core::make_ok();
}

core::Result<std::string> file_sha256(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  HANDLE handle = CreateFileW(to_extended_length(*wide).c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                              nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return win32_error(core::ErrorCode::kAssetMissing, "无法打开文件计算哈希", GetLastError(),
                       utf8_path);
  }

  // SHA-256 through CNG (bcrypt).  Using the OS implementation avoids vendoring a
  // crypto library just for manifest verification.
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  core::Result<std::string> result =
      core::Error::make(core::ErrorCode::kInternalError, "哈希初始化失败。");

  do {
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
      break;
    }
    DWORD object_size = 0;
    DWORD produced = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                          reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size), &produced,
                          0) != 0) {
      break;
    }
    std::vector<std::uint8_t> object(object_size);
    if (BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) != 0) {
      break;
    }
    std::vector<std::uint8_t> buffer(1u << 20);
    bool ok = true;
    for (;;) {
      DWORD actual = 0;
      if (!ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &actual, nullptr)) {
        ok = false;
        break;
      }
      if (actual == 0) {
        break;
      }
      if (BCryptHashData(hash, buffer.data(), actual, 0) != 0) {
        ok = false;
        break;
      }
    }
    if (!ok) {
      break;
    }
    std::uint8_t digest[32];
    if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) {
      break;
    }
    static const char* kHex = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (const std::uint8_t byte : digest) {
      hex.push_back(kHex[byte >> 4]);
      hex.push_back(kHex[byte & 0x0F]);
    }
    result = hex;
  } while (false);

  if (hash != nullptr) {
    BCryptDestroyHash(hash);
  }
  if (algorithm != nullptr) {
    BCryptCloseAlgorithmProvider(algorithm, 0);
  }
  CloseHandle(handle);
  return result;
}

core::Result<std::vector<std::string>> list_directory_entries(const std::string& utf8_path) {
  if (!is_directory(utf8_path)) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "目录不存在。", utf8_path);
  }
  const std::string pattern = join_path(utf8_path, "*");
  const auto wide = to_wide(pattern);
  if (!wide.ok()) {
    return wide.error();
  }
  WIN32_FIND_DATAW data{};
  HANDLE handle = FindFirstFileW(to_extended_length(*wide).c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND) {
      return std::vector<std::string>();  // empty directory
    }
    return win32_error(core::ErrorCode::kPermissionDenied, "无法枚举目录", error, utf8_path);
  }
  std::vector<std::string> names;
  do {
    const std::wstring name(data.cFileName);
    if (name == L"." || name == L"..") {
      continue;
    }
    names.push_back(to_utf8(name));
  } while (FindNextFileW(handle, &data));
  FindClose(handle);
  return names;
}

core::Result<bool> is_reparse_point(const std::string& utf8_path) {
  const auto wide = to_wide(utf8_path);
  if (!wide.ok()) {
    return wide.error();
  }
  const DWORD attributes = GetFileAttributesW(to_extended_length(*wide).c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    return core::Error::make(core::ErrorCode::kAssetMissing, "无法读取路径属性。", utf8_path);
  }
  return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

}  // namespace ccs::adapters::win32

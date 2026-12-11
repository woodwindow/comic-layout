#include "ccs/core/asset_scan.h"

#include <algorithm>

#include "ccs/core/natural_sort.h"

namespace ccs::core {
namespace {

// utils.SUPPORTED_EXT
constexpr std::string_view kGeneralExtensions[] = {
    ".png", ".jpg", ".jpeg", ".bmp", ".webp", ".tif", ".tiff",
};

// _selector_scan_task's valid_ext: note .gif present, .tif absent.
constexpr std::string_view kSelectorExtensions[] = {
    ".png", ".jpg", ".jpeg", ".bmp", ".gif", ".tiff", ".webp",
};

std::string_view extension_of(std::string_view file_name) {
  const auto dot = file_name.find_last_of('.');
  if (dot == std::string_view::npos) {
    return {};
  }
  return file_name.substr(dot);
}

}  // namespace

const char* scan_policy_name(ScanPolicy policy) noexcept {
  switch (policy) {
    case ScanPolicy::kGeneralNatural:
      return "general_natural";
    case ScanPolicy::kImageSelector:
      return "image_selector";
    case ScanPolicy::kGeneralFilesystemOrder:
      return "general_filesystem_order";
  }
  return "general_natural";
}

std::vector<std::string_view> scan_extensions(ScanPolicy policy) {
  if (policy == ScanPolicy::kImageSelector) {
    return std::vector<std::string_view>(std::begin(kSelectorExtensions),
                                         std::end(kSelectorExtensions));
  }
  return std::vector<std::string_view>(std::begin(kGeneralExtensions),
                                       std::end(kGeneralExtensions));
}

bool scan_accepts_name(ScanPolicy policy, std::string_view file_name) {
  std::string_view ext = extension_of(file_name);
  if (ext.empty()) {
    return false;
  }
  for (const std::string_view candidate : scan_extensions(policy)) {
    if (ext.size() != candidate.size()) {
      continue;
    }
    bool match = true;
    for (std::size_t i = 0; i < ext.size(); ++i) {
      char a = ext[i];
      char b = candidate[i];
      if (a >= 'A' && a <= 'Z') {
        a = static_cast<char>(a - 'A' + 'a');
      }
      if (b >= 'A' && b <= 'Z') {
        b = static_cast<char>(b - 'A' + 'a');
      }
      if (a != b) {
        match = false;
        break;
      }
    }
    if (match) {
      return true;
    }
  }
  return false;
}

std::vector<ScannedFile> sort_scanned_files(ScanPolicy policy, std::vector<ScannedFile> files) {
  if (policy == ScanPolicy::kGeneralFilesystemOrder) {
    // The legacy os.listdir order is not reproducible across machines; the point of
    // recording it is to keep ONE order for the session.  Preserve the incoming
    // sequence rather than pretending it can be regenerated.
    std::stable_sort(files.begin(), files.end(), [](const ScannedFile& a, const ScannedFile& b) {
      return a.sequence < b.sequence;
    });
    return files;
  }

  if (policy == ScanPolicy::kImageSelector) {
    // _selector_scan_task sorts by os.path.basename(path).lower() -- a plain byte
    // comparison of the lowercased UTF-8 name.  NOT natural order: "10.png" sorts
    // before "9.png".  Reproduced because the legacy selector behaved that way.
    std::stable_sort(files.begin(), files.end(),
                     [](const ScannedFile& a, const ScannedFile& b) {
                       return py_casefold(a.relative_name) < py_casefold(b.relative_name);
                     });
    return files;
  }

  // General: utils.natural_sort_key on the file name.
  std::stable_sort(files.begin(), files.end(), [](const ScannedFile& a, const ScannedFile& b) {
    return compare_natural(a.relative_name, b.relative_name) < 0;
  });
  return files;
}

const char* sort_field_name(SortField field) noexcept {
  switch (field) {
    case SortField::kName:
      return "name";
    case SortField::kModified:
      return "modified";
    case SortField::kSize:
      return "size";
    case SortField::kCreated:
      return "created";
    case SortField::kType:
      return "type";
  }
  return "name";
}

std::vector<ScannedFile> sort_by_field(std::vector<ScannedFile> files, SortField field,
                                       bool descending) {
  auto less = [field](const ScannedFile& a, const ScannedFile& b) {
    switch (field) {
      case SortField::kName:
        return compare_natural(a.relative_name, b.relative_name) < 0;
      case SortField::kModified:
        return a.modified_ticks < b.modified_ticks;
      case SortField::kSize:
        return a.size_bytes < b.size_bytes;
      case SortField::kCreated:
        return a.created_ticks < b.created_ticks;
      case SortField::kType: {
        // Legacy: os.path.splitext(path)[1].lower() -- the extension, lowercased,
        // compared as plain bytes.
        const std::string ext_a = py_casefold(std::string(extension_of(a.relative_name)));
        const std::string ext_b = py_casefold(std::string(extension_of(b.relative_name)));
        return ext_a < ext_b;
      }
    }
    return false;
  };

  // Python's list.sort(reverse=True) is NOT the same as sorting with an inverted
  // comparator: reverse=True keeps the relative order of equal keys.  std::stable_sort
  // with an inverted comparator preserves that too, so both paths stay stable.
  std::stable_sort(files.begin(), files.end(), [&](const ScannedFile& a, const ScannedFile& b) {
    return descending ? less(b, a) : less(a, b);
  });
  return files;
}

bool is_temp_candidate(std::string_view directory_name) {
  // Legacy: `"temp" in p.name.casefold()`.  casefold is applied to the whole name,
  // so a name containing "TEMP" or "－temp" matches.
  const std::string folded = py_casefold(directory_name);
  return folded.find("temp") != std::string::npos;
}

}  // namespace ccs::core

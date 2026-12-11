#include "ccs/core/result.h"

namespace ccs::core {

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::kNone:
      return "NONE";
    case ErrorCode::kInvalidArgument:
      return "INVALID_ARGUMENT";
    case ErrorCode::kUnsupportedProtocol:
      return "UNSUPPORTED_PROTOCOL";
    case ErrorCode::kStaleVersion:
      return "STALE_VERSION";
    case ErrorCode::kSourceChanged:
      return "SOURCE_CHANGED";
    case ErrorCode::kAssetMissing:
      return "ASSET_MISSING";
    case ErrorCode::kUnsupportedFormat:
      return "UNSUPPORTED_FORMAT";
    case ErrorCode::kOutputConflict:
      return "OUTPUT_CONFLICT";
    case ErrorCode::kUnsafePath:
      return "UNSAFE_PATH";
    case ErrorCode::kPermissionDenied:
      return "PERMISSION_DENIED";
    case ErrorCode::kDiskFull:
      return "DISK_FULL";
    case ErrorCode::kMemoryLimit:
      return "MEMORY_LIMIT";
    case ErrorCode::kPdfPasswordRequired:
      return "PDF_PASSWORD_REQUIRED";
    case ErrorCode::kPdfError:
      return "PDF_ERROR";
    case ErrorCode::kRuntimeUnavailable:
      return "RUNTIME_UNAVAILABLE";
    case ErrorCode::kInternalError:
      return "INTERNAL_ERROR";
    case ErrorCode::kCancelled:
      return "CANCELLED";
  }
  return "INTERNAL_ERROR";
}

}  // namespace ccs::core

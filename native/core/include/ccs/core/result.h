// Result type used across the core and application layers.
//
// The core never throws for user-facing problems: a bad page count, an
// unreadable asset or a stale plan version is a value, not an exception, so every
// call site is forced to look at it.  Genuine programming errors still raise.
#ifndef CCS_CORE_RESULT_H_
#define CCS_CORE_RESULT_H_

#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace ccs::core {

// Error codes shared with the frontend protocol (see 03-数据模型与通信协议.md §4).
enum class ErrorCode {
  kNone,
  kInvalidArgument,
  kUnsupportedProtocol,
  kStaleVersion,
  kSourceChanged,
  kAssetMissing,
  kUnsupportedFormat,
  kOutputConflict,
  kUnsafePath,
  kPermissionDenied,
  kDiskFull,
  kMemoryLimit,
  kPdfPasswordRequired,
  kPdfError,
  kRuntimeUnavailable,
  kInternalError,
  kCancelled,
};

// Stable wire name, used verbatim in protocol responses and logs.
[[nodiscard]] const char* error_code_name(ErrorCode code) noexcept;

struct Error {
  // kNone means "no error".  This matters: callers use a default-constructed Error as a
  // sentinel and test `code != kNone`, so defaulting to kInternalError would make every
  // such check report a spurious failure.
  ErrorCode code = ErrorCode::kNone;
  std::string message;
  // Extra context for the UI (file name, page index, ...).  Never contains
  // secrets or full file contents.
  std::string details;
  bool retryable = false;

  [[nodiscard]] bool has_value() const noexcept { return code != ErrorCode::kNone; }

  [[nodiscard]] static Error make(ErrorCode code, std::string message, std::string details = {},
                                  bool retryable = false) {
    return Error{code, std::move(message), std::move(details), retryable};
  }
};

// Either a value or an Error.  Never both, so callers cannot accidentally use a
// half-valid result the way a status-code + out-param API allows.
template <typename T>
class Result {
 public:
  Result(T value) : storage_(std::move(value)) {}          // NOLINT(google-explicit-constructor)
  Result(Error error) : storage_(std::move(error)) {}      // NOLINT(google-explicit-constructor)

  [[nodiscard]] bool ok() const noexcept {
    return std::holds_alternative<T>(storage_);
  }
  [[nodiscard]] explicit operator bool() const noexcept { return ok(); }

  [[nodiscard]] T& value() & { return std::get<T>(storage_); }
  [[nodiscard]] const T& value() const& { return std::get<T>(storage_); }
  [[nodiscard]] T&& value() && { return std::get<T>(std::move(storage_)); }

  [[nodiscard]] const Error& error() const& { return std::get<Error>(storage_); }
  [[nodiscard]] Error& error() & { return std::get<Error>(storage_); }

  // Convenience for the common "return the value or propagate the error" shape.
  [[nodiscard]] const T* operator->() const { return &value(); }
  [[nodiscard]] T* operator->() { return &value(); }
  [[nodiscard]] const T& operator*() const& { return value(); }
  [[nodiscard]] T& operator*() & { return value(); }

 private:
  std::variant<T, Error> storage_;
};

// Specialisation for operations that only report success or failure.
template <>
class Result<void> {
 public:
  Result() : error_(std::nullopt) {}  // NOLINT(google-explicit-constructor)

  // An Error whose code is kNone means "no error": this keeps the constructor usable as a
  // pass-through from helpers that return a default-constructed Error to mean success.
  Result(Error error)  // NOLINT(google-explicit-constructor)
      : error_(error.code == ErrorCode::kNone ? std::nullopt
                                             : std::optional<Error>(std::move(error))) {}

  [[nodiscard]] bool ok() const noexcept { return !error_.has_value(); }
  [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
  [[nodiscard]] const Error& error() const& {
    // Never return a reference to a null optional: an unchecked call would be undefined
    // behaviour.  A static "no error" value keeps a buggy caller safe and diagnosable.
    static const Error kNoError{};
    return error_.has_value() ? *error_ : kNoError;
  }

 private:
  std::optional<Error> error_;
};

inline Result<void> make_ok() { return Result<void>{}; }

}  // namespace ccs::core

#endif  // CCS_CORE_RESULT_H_

// Python-compatible numeric primitives for the legacy-v1 compatibility mode.
//
// The legacy program is Python, so every geometry value in the golden samples
// carries Python semantics: ties-to-even rounding, truncation toward zero for
// int(), and floor division for //.  C++ defaults differ for all three:
//
//   * std::round rounds half away from zero, Python rounds half to even.
//   * static_cast<int> truncates toward zero but is UB on overflow, and Python
//     integers are unbounded.
//   * C++ integer division also truncates toward zero, Python floors, so
//     -7 // 2 is -4 in Python and -3 in C++.
//
// Negative results are not hypothetical: the cover canvas centres the full
// unfold image inside a smaller canvas, which produces negative offsets, and
// those offsets feed directly into both the canvas window intersection and the
// guide/crop-mark geometry.
#ifndef CCS_CORE_PY_NUMERIC_H_
#define CCS_CORE_PY_NUMERIC_H_

#include <cmath>
#include <cstdint>
#include <limits>

namespace ccs::core {

// Python 3 round(): round half to even, returning the nearest integer.
//
// Both Python and the legacy program only ever call round() on values that fit
// comfortably in a 32-bit integer (millimetres at <= 1200 DPI), so saturated
// results are reported through the out-parameter rather than silently wrapping.
struct RoundResult {
  std::int64_t value = 0;
  bool overflow = false;
};

[[nodiscard]] RoundResult py_round_i64(double value) noexcept;

// Python round() returning a double, matching the built-in for float input.
[[nodiscard]] double py_round_f64(double value) noexcept;

// Python's int() applied to a float: truncation toward zero.
[[nodiscard]] std::int64_t py_int_trunc(double value) noexcept;

// Python's // for two integers: floor division.  Division by zero is a
// programming error; callers must validate before calling.
[[nodiscard]] constexpr std::int64_t py_floor_div(std::int64_t a, std::int64_t b) noexcept {
  const std::int64_t quotient = a / b;
  const std::int64_t remainder = a % b;
  // Adjust when the operands have opposite signs and the division was inexact.
  if ((remainder != 0) && ((remainder < 0) != (b < 0))) {
    return quotient - 1;
  }
  return quotient;
}

// Python's % operator, which pairs with floor division so that the result takes
// the sign of the divisor.
[[nodiscard]] constexpr std::int64_t py_mod(std::int64_t a, std::int64_t b) noexcept {
  const std::int64_t remainder = a % b;
  if ((remainder != 0) && ((remainder < 0) != (b < 0))) {
    return remainder + b;
  }
  return remainder;
}

// Convenience wrapper used across the layout code: round and assert the result
// is representable.  Values outside the int32 range indicate a configuration or
// asset size that must be rejected, never wrapped.
inline constexpr std::int64_t kInt32Max = std::numeric_limits<std::int32_t>::max();
inline constexpr std::int64_t kInt32Min = std::numeric_limits<std::int32_t>::min();

[[nodiscard]] inline bool py_round_i32(double value, std::int32_t& out) noexcept {
  const RoundResult result = py_round_i64(value);
  if (result.overflow || result.value > kInt32Max || result.value < kInt32Min) {
    return false;
  }
  out = static_cast<std::int32_t>(result.value);
  return true;
}

}  // namespace ccs::core

#endif  // CCS_CORE_PY_NUMERIC_H_

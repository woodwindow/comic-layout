#include "ccs/core/py_numeric.h"

#include <cfenv>
#include <limits>

namespace ccs::core {
namespace {

constexpr std::int64_t kMaxExactIntegerInDouble = 1LL << 53;

// Round half to even using the current floating point rounding mode.
// rint() implements ties-to-even when the default FE_TONEAREST mode is active,
// which is the mode Python relies on as well.
double rint_to_even(double value) noexcept {
  return std::nearbyint(value);
}

}  // namespace

RoundResult py_round_i64(double value) noexcept {
  RoundResult result;
  if (!std::isfinite(value)) {
    // Python raises on non-finite input; the native layer reports it as an
    // overflow so callers surface INVALID_ARGUMENT instead of silently
    // producing a nonsense coordinate.
    result.overflow = true;
    return result;
  }
  const double rounded = rint_to_even(value);
  // Values beyond 2^53 cannot be represented exactly and are far outside any
  // legitimate layout dimension.
  if (rounded >= static_cast<double>(kMaxExactIntegerInDouble) ||
      rounded <= -static_cast<double>(kMaxExactIntegerInDouble)) {
    result.overflow = true;
    return result;
  }
  result.value = static_cast<std::int64_t>(rounded);
  return result;
}

double py_round_f64(double value) noexcept {
  return rint_to_even(value);
}

std::int64_t py_int_trunc(double value) noexcept {
  if (!std::isfinite(value)) {
    return 0;
  }
  const double truncated = std::trunc(value);
  if (truncated >= static_cast<double>(kMaxExactIntegerInDouble) ||
      truncated <= -static_cast<double>(kMaxExactIntegerInDouble)) {
    // Saturate rather than invoke UB; callers validate ranges beforehand.
    return truncated > 0 ? std::numeric_limits<std::int64_t>::max()
                         : std::numeric_limits<std::int64_t>::min();
  }
  return static_cast<std::int64_t>(truncated);
}

}  // namespace ccs::core

// Python-compatible natural sort keys and text helpers.
//
// Legacy behaviour (utils.natural_sort_key):
//
//     re.split(r"(\d+)", value)
//     -> int(part) if part.isdigit() else part.casefold()
//
// Returning a heterogeneous list of ints and strings is what makes the ordering
// work: Python compares element-wise and a short list sorts before a longer one
// with an equal prefix.  We reproduce that as an alternating sequence of text
// and numeric runs, so that
//
//     1.png  2.png  10.png          sorts as 1, 2, 10
//     A/a.png  a.png                groups by case-folded text
//     page1  page01  page001        ties break by run-order
//
// Digit runs are compared as arbitrary-precision values: Python's int() has no
// width limit, so "9"*4000 must still compare correctly.  Run lengths beyond
// 18 digits are compared by (significant digit count, digit string) which is
// exactly the numeric order for unsigned decimal integers.
#ifndef CCS_CORE_NATURAL_SORT_H_
#define CCS_CORE_NATURAL_SORT_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ccs::core {

// One element of a Python natural sort key.
struct SortKeyElement {
  enum class Kind : std::uint8_t { kText, kNumber };

  Kind kind = Kind::kText;

  // For kText: the case-folded UTF-8 text.
  std::string text;

  // For kNumber: the decimal representation without leading zeros, so that an
  // empty string means zero.  Comparisons use significant digit count first.
  std::string digits;

  // Numeric comparison: shorter significant digit string is smaller, then
  // lexicographic on the digits (both are ASCII digits, so byte order is fine).
  [[nodiscard]] static int CompareNumbers(const std::string& lhs, const std::string& rhs) noexcept {
    if (lhs.size() != rhs.size()) {
      return lhs.size() < rhs.size() ? -1 : 1;
    }
    const int cmp = lhs.compare(rhs);
    if (cmp == 0) return 0;
    return cmp < 0 ? -1 : 1;
  }
};

// Python's str.casefold() for a UTF-8 string.  Implements full case folding from
// the generated Unicode tables, which is not the same as simple lowercasing
// (German sharp s folds to "ss", the fi ligature folds to "fi").
[[nodiscard]] std::string py_casefold(std::string_view utf8);

// Python's re \d test for a single code point: general category Nd, which is the
// same set as str.isdecimal().
[[nodiscard]] bool py_is_digit(char32_t code_point) noexcept;

// True when the code point is a decimal digit and returns its value.
[[nodiscard]] bool py_decimal_value(char32_t code_point, std::uint32_t& value) noexcept;

// True when every code point of the UTF-8 string is a digit in Python's sense.
[[nodiscard]] bool py_is_digits(std::string_view utf8);

// Build the Python natural sort key for a file name.
[[nodiscard]] std::vector<SortKeyElement> make_natural_sort_key(std::string_view utf8);

// Compare two natural sort keys with Python list ordering semantics.
[[nodiscard]] int compare_natural_sort_keys(const std::vector<SortKeyElement>& lhs,
                                            const std::vector<SortKeyElement>& rhs) noexcept;

// Convenience wrapper: compare two names directly.
[[nodiscard]] int compare_natural(std::string_view lhs, std::string_view rhs);

// Decode the next UTF-8 code point.  Invalid sequences decode to 0xFFFD so that
// sorting never inspects uninitialised memory; the caller validates separately.
[[nodiscard]] char32_t utf8_next(std::string_view text, std::size_t& index) noexcept;

// Append a code point encoded as UTF-8.
void utf8_append(std::string& out, char32_t code_point);

}  // namespace ccs::core

#endif  // CCS_CORE_NATURAL_SORT_H_

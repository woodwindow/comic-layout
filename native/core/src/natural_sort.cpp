#include "ccs/core/natural_sort.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace ccs::core {

namespace detail::unicode {
// Generated tables of Python's \d code point runs and full case folding pairs.
#include "unicode_tables.inc"
}  // namespace detail::unicode

// Short local alias so the lookup helpers below stay readable.
namespace ucd = detail::unicode;

namespace {

constexpr char32_t kReplacementCharacter = 0xFFFD;

const ucd::DecimalDigitRun* find_digit_run(char32_t code_point) noexcept {
  const auto* begin = std::begin(ucd::kDecimalDigitRuns);
  const auto* end = std::end(ucd::kDecimalDigitRuns);
  const auto* it = std::lower_bound(
      begin, end, code_point,
      [](const ucd::DecimalDigitRun& run, char32_t value) { return run.last < value; });
  if (it != end && it->first <= code_point && code_point <= it->last) {
    return it;
  }
  return nullptr;
}

const ucd::CaseFoldEntry* find_case_fold(char32_t code_point) noexcept {
  const auto* begin = std::begin(ucd::kCaseFoldEntries);
  const auto* end = std::end(ucd::kCaseFoldEntries);
  const auto* it = std::lower_bound(
      begin, end, code_point,
      [](const ucd::CaseFoldEntry& entry, char32_t value) { return entry.code_point < value; });
  if (it != end && it->code_point == code_point) {
    return it;
  }
  return nullptr;
}

std::size_t utf8_sequence_length(std::uint8_t lead) noexcept {
  if (lead < 0x80) return 1;
  if ((lead & 0xE0) == 0xC0) return 2;
  if ((lead & 0xF0) == 0xE0) return 3;
  if ((lead & 0xF8) == 0xF0) return 4;
  return 1;  // invalid lead: consume one byte and emit U+FFFD
}

}  // namespace

char32_t utf8_next(std::string_view text, std::size_t& index) noexcept {
  if (index >= text.size()) {
    return 0;
  }
  const auto lead = static_cast<std::uint8_t>(text[index]);
  const std::size_t length = utf8_sequence_length(lead);
  if (length == 1 || index + length > text.size()) {
    if (lead < 0x80) {
      ++index;
      return lead;
    }
    ++index;
    return kReplacementCharacter;
  }
  char32_t value = 0;
  switch (length) {
    case 2:
      value = static_cast<char32_t>(lead & 0x1F);
      break;
    case 3:
      value = static_cast<char32_t>(lead & 0x0F);
      break;
    default:
      value = static_cast<char32_t>(lead & 0x07);
      break;
  }
  for (std::size_t k = 1; k < length; ++k) {
    const auto trail = static_cast<std::uint8_t>(text[index + k]);
    if ((trail & 0xC0) != 0x80) {
      ++index;
      return kReplacementCharacter;
    }
    value = (value << 6) | static_cast<char32_t>(trail & 0x3F);
  }
  index += length;
  return value;
}

void utf8_append(std::string& out, char32_t code_point) {
  if (code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF)) {
    code_point = kReplacementCharacter;
  }
  if (code_point < 0x80) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else if (code_point < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  }
}

bool py_is_digit(char32_t code_point) noexcept {
  // The natural sort key is built by re.split(r"(\d+)"), and Python's \d matches
  // exactly the code points whose category is Nd -- the same set as
  // str.isdecimal().  (str.isdigit() is a 128-code-point superset of digit-like
  // characters such as SUPERSCRIPT TWO; those never form a numeric run, so they
  // stay inside the text part and are case folded like any other character.)
  // Measuring the generator output against Python confirmed that
  // re.match(r"\d", c) and c.isdecimal() agree on all 1,114,112 code points.
  return find_digit_run(code_point) != nullptr;
}

bool py_decimal_value(char32_t code_point, std::uint32_t& value) noexcept {
  const auto* run = find_digit_run(code_point);
  if (run == nullptr) {
    return false;
  }
  value = run->value_of_first + static_cast<std::uint32_t>(code_point - run->first);
  return true;
}

bool py_is_digits(std::string_view utf8) {
  if (utf8.empty()) {
    return false;
  }
  std::size_t index = 0;
  while (index < utf8.size()) {
    const char32_t code_point = utf8_next(utf8, index);
    if (!py_is_digit(code_point)) {
      return false;
    }
  }
  return true;
}

std::string py_casefold(std::string_view utf8) {
  std::string out;
  out.reserve(utf8.size());
  std::size_t index = 0;
  while (index < utf8.size()) {
    const char32_t code_point = utf8_next(utf8, index);
    if (const auto* entry = find_case_fold(code_point); entry != nullptr) {
      out.append(entry->folded, entry->folded_length);
    } else {
      utf8_append(out, code_point);
    }
  }
  return out;
}

namespace {

// Convert a run of digit code points into Python's int() decimal form: strip
// leading zeros, keep the remaining ASCII digits.
std::string normalise_digits(std::string_view utf8) {
  std::string digits;
  digits.reserve(utf8.size());
  std::size_t index = 0;
  while (index < utf8.size()) {
    const char32_t code_point = utf8_next(utf8, index);
    std::uint32_t value = 0;
    if (!py_decimal_value(code_point, value)) {
      // Python's int() rejects non-decimal digits; the legacy code only reaches
      // here through str.isdigit(), so mirror Python and ignore the character
      // rather than invent a value.
      continue;
    }
    if (digits.empty() && value == 0) {
      continue;
    }
    digits.push_back(static_cast<char>('0' + value));
  }
  return digits;  // empty string denotes zero
}

}  // namespace

std::vector<SortKeyElement> make_natural_sort_key(std::string_view utf8) {
  std::vector<SortKeyElement> key;
  std::size_t index = 0;
  std::string text_buffer;

  auto flush_text = [&]() {
    if (!text_buffer.empty()) {
      SortKeyElement element;
      element.kind = SortKeyElement::Kind::kText;
      element.text = std::move(text_buffer);
      text_buffer.clear();
      key.push_back(std::move(element));
    }
  };

  while (index < utf8.size()) {
    const std::size_t start = index;
    // Find the extent of the digit or non-digit run in code points, but slice
    // by byte offsets so the original UTF-8 text is preserved.
    std::size_t run_end = start;
    bool run_is_digits = false;
    while (run_end < utf8.size()) {
      std::size_t probe = run_end;
      const char32_t code_point = utf8_next(utf8, probe);
      const bool is_digit = py_is_digit(code_point);
      if (run_end == start) {
        run_is_digits = is_digit;
      } else if (is_digit != run_is_digits) {
        break;
      }
      run_end = probe;
    }
    const std::string_view slice = utf8.substr(start, run_end - start);
    if (run_is_digits) {
      flush_text();
      SortKeyElement element;
      element.kind = SortKeyElement::Kind::kNumber;
      element.digits = normalise_digits(slice);
      key.push_back(std::move(element));
    } else {
      text_buffer += py_casefold(slice);
    }
    index = run_end;
  }
  flush_text();
  return key;
}

int compare_natural_sort_keys(const std::vector<SortKeyElement>& lhs,
                             const std::vector<SortKeyElement>& rhs) noexcept {
  const std::size_t limit = std::min(lhs.size(), rhs.size());
  for (std::size_t i = 0; i < limit; ++i) {
    const SortKeyElement& a = lhs[i];
    const SortKeyElement& b = rhs[i];
    // Python compares list elements pairwise; a type mismatch between the two
    // keys cannot happen for well-formed names because the split alternates, but
    // ordering it deterministically keeps the sort total.
    if (a.kind != b.kind) {
      return a.kind == SortKeyElement::Kind::kNumber ? -1 : 1;
    }
    int cmp = 0;
    if (a.kind == SortKeyElement::Kind::kNumber) {
      cmp = SortKeyElement::CompareNumbers(a.digits, b.digits);
    } else {
      cmp = a.text.compare(b.text);
      if (cmp != 0) {
        cmp = cmp < 0 ? -1 : 1;
      }
    }
    if (cmp != 0) {
      return cmp;
    }
  }
  if (lhs.size() == rhs.size()) return 0;
  return lhs.size() < rhs.size() ? -1 : 1;
}

int compare_natural(std::string_view lhs, std::string_view rhs) {
  return compare_natural_sort_keys(make_natural_sort_key(lhs), make_natural_sort_key(rhs));
}

}  // namespace ccs::core

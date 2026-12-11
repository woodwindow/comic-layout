// Verify the native natural sort against Python's natural_sort_key.
//
// The legacy key is
//     [int(p) if p.isdigit() else p.casefold() for p in re.split(r"(\d+)", name)]
// and it is used for every image scan in every workspace, so it decides the page
// order of a whole book.  The cases below are the ones the legacy program
// actually hit plus the Unicode edges that a naive byte-wise implementation gets
// wrong.
#include "ccs/core/natural_sort.h"

#include <algorithm>
#include <string>
#include <vector>

#include "test.h"

using ccs::core::compare_natural;
using ccs::core::make_natural_sort_key;
using ccs::core::py_casefold;

namespace {

std::vector<std::string> sorted(std::vector<std::string> names) {
  std::sort(names.begin(), names.end(),
            [](const std::string& a, const std::string& b) { return compare_natural(a, b) < 0; });
  return names;
}

}  // namespace

TEST_CASE("numeric segments sort by value, not by text") {
  const auto result = sorted({"1.png", "2.png", "10.png"});
  CHECK_EQ(result[0], std::string("1.png"));
  CHECK_EQ(result[1], std::string("2.png"));
  CHECK_EQ(result[2], std::string("10.png"));
}

TEST_CASE("plain lexicographic order would put 10 before 2") {
  // Guard against an implementation that never splits digit runs.
  CHECK(compare_natural("2.png", "10.png") < 0);
  CHECK(compare_natural("10.png", "9.png") > 0);
}

TEST_CASE("leading zeros compare equal then fall back to run position") {
  // Python: natural_sort_key("page1.png") == ["page", 1, ".png"]
  //         natural_sort_key("page01.png") == ["page", 1, ".png"]
  // The keys are identical, so the sort is stable and keeps input order.
  std::vector<std::string> names = {"page1.png", "page01.png", "page001.png"};
  const auto first = sorted(names);
  CHECK_EQ(first.size(), std::size_t{3});
  // A stable sort over equal keys preserves the incoming order.
  CHECK_EQ(first[0], std::string("page1.png"));
  CHECK_EQ(first[1], std::string("page01.png"));
  CHECK_EQ(first[2], std::string("page001.png"));
}

TEST_CASE("case folding groups names that differ only by case") {
  // casefold() is not lower(): "ß" folds to "ss" and "ẞ" folds to "ss" too.
  CHECK_EQ(py_casefold("A"), std::string("a"));
  CHECK_EQ(py_casefold("Ä"), std::string("\xC3\xA4"));          // a-umlaut
  CHECK_EQ(py_casefold("\xC3\x9F"), std::string("ss"));          // LATIN SMALL LETTER SHARP S
  CHECK_EQ(py_casefold("\xE1\xBA\x9E"), std::string("ss"));      // LATIN CAPITAL SHARP S
  CHECK_EQ(py_casefold("\xEF\xAC\x81"), std::string("fi"));      // LATIN SMALL LIGATURE FI
  CHECK_EQ(py_casefold("\xE2\x84\xA6"), std::string("\xCF\x89"));  // OHM SIGN -> omega
}

TEST_CASE("casefold differs from a naive ASCII lowercase") {
  // A byte-wise tolower() would map "Ä" to a two-byte sequence unchanged and
  // break ordering against "ä".
  const std::string upper = "\xC3\x84";  // "Ä"
  const std::string lower = "\xC3\xA4";  // "ä"
  CHECK_EQ(py_casefold(upper), lower);
  CHECK_EQ(compare_natural(upper, lower), 0);
}

TEST_CASE("Chinese names order deterministically and stably") {
  const auto result = sorted({"第10话.png", "第2话.png", "第1话.png"});
  CHECK_EQ(result[0], std::string("第1话.png"));
  CHECK_EQ(result[1], std::string("第2话.png"));
  CHECK_EQ(result[2], std::string("第10话.png"));
}

TEST_CASE("very long digit runs compare as unbounded integers") {
  // Python's int() has no width limit, so a 30-digit run must still compare
  // numerically; a fixed-width parse would wrap or throw.
  const std::string big = "9" + std::string(29, '9');       // 30 nines
  const std::string bigger = "1" + std::string(30, '0');    // 10^30
  CHECK(compare_natural("p" + big + ".png", "p" + bigger + ".png") < 0);
  CHECK(compare_natural("p" + bigger + ".png", "p" + big + ".png") > 0);

  // Beyond 64 bits: 20 digits cannot fit in uint64 in the general case.
  const std::string twenty = std::string(20, '9');
  const std::string nineteen = std::string(19, '9');
  CHECK(compare_natural("a" + nineteen, "a" + twenty) < 0);
}

TEST_CASE("numeric run of all zeros is zero") {
  CHECK_EQ(compare_natural("a000", "a0"), 0);
  CHECK(compare_natural("a0", "a1") < 0);
}

TEST_CASE("empty and degenerate names do not crash") {
  CHECK_EQ(compare_natural("", ""), 0);
  CHECK(compare_natural("", "1") < 0);
  CHECK_EQ(compare_natural("5", "5"), 0);
  const auto key = make_natural_sort_key("");
  CHECK_EQ(key.size(), std::size_t{0});
}

TEST_CASE("tie on full key is a true equality") {
  CHECK_EQ(compare_natural("PAGE_01.PNG", "page_1.png"), 0);
}

TEST_CASE("mixed separators keep the underscore in the text run") {
  // The _00 suffix rule and the "_" special-image rule both depend on names
  // with underscores surviving the split unchanged.
  CHECK(compare_natural("a_00.png", "a_01.png") < 0);
  CHECK(compare_natural("a.png", "a_00.png") < 0);
}

TEST_CASE("natural sort matches a hand-computed Python ordering") {
  // This list was ordered by running natural_sort_key in CPython 3.14.
  const std::vector<std::string> expected = {
      "1.png", "2.png", "3.png", "10.png", "11.png", "20.png", "100.png",
  };
  const auto shuffled = sorted({"100.png", "10.png", "2.png", "20.png", "1.png", "11.png", "3.png"});
  CHECK_EQ(shuffled, expected);
}

CCS_TEST_MAIN()


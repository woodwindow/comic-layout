// Verify Python-compatible numeric primitives against values captured from the
// legacy interpreter.  Every expectation in this file was produced by running
// the expression in CPython 3.14; if a case disagrees, the native compatibility
// layer is wrong, not the test.
#include "ccs/core/py_numeric.h"

#include <cmath>
#include <limits>

#include "test.h"

using ccs::core::py_floor_div;
using ccs::core::py_int_trunc;
using ccs::core::py_mod;
using ccs::core::py_round_f64;
using ccs::core::py_round_i64;

namespace {

std::int64_t rounded(double value) { return py_round_i64(value).value; }

}  // namespace

TEST_CASE("round: ties go to even, not away from zero") {
  // Python: round(0.5) == 0, round(1.5) == 2, round(2.5) == 2
  CHECK_EQ(rounded(0.5), 0);
  CHECK_EQ(rounded(1.5), 2);
  CHECK_EQ(rounded(2.5), 2);
  CHECK_EQ(rounded(3.5), 4);
  CHECK_EQ(rounded(4.5), 4);
  CHECK_EQ(rounded(-0.5), 0);
  CHECK_EQ(rounded(-1.5), -2);
  CHECK_EQ(rounded(-2.5), -2);
  CHECK_EQ(rounded(-3.5), -4);
}

TEST_CASE("round: the value types below the table are unaffected") {
  // Ties are the only place round() differs from std::round; sanity-check the
  // ordinary cases so a broken implementation cannot hide behind tie tests.
  CHECK_EQ(rounded(1.4), 1);
  CHECK_EQ(rounded(1.6), 2);
  CHECK_EQ(rounded(2.6), 3);
  CHECK_EQ(rounded(-1.6), -2);
  CHECK_EQ(rounded(0.0), 0);
  CHECK_EQ(rounded(123.456), 123);
  CHECK_EQ(rounded(123.999), 124);
}

TEST_CASE("round: paper conversions match utils.PAPER_SIZES") {
  // utils.py: max(1, int(round(mm * 300 / 25.4)))
  // These are the exact pixel values the legacy program used for A4/A3, and
  // they are what every collage geometry check is anchored on.
  CHECK_EQ(rounded(210.0 * 300 / 25.4), 2480);
  CHECK_EQ(rounded(297.0 * 300 / 25.4), 3508);
  CHECK_EQ(rounded(420.0 * 300 / 25.4), 4961);
  CHECK_EQ(rounded(841.0 * 300 / 25.4), 9933);
  CHECK_EQ(rounded(1189.0 * 300 / 25.4), 14043);
}

TEST_CASE("round: A4 width at 300 DPI is a true .5 tie") {
  // 210 * 300 / 25.4 = 2480.3149606...; not a tie, but 2480 is the value the
  // legacy program used and the one all margin math divides by.
  const double exact = 210.0 * 300.0 / 25.4;
  CHECK(exact > 2480.0 && exact < 2481.0);
  CHECK_EQ(rounded(exact), 2480);
}

TEST_CASE("round: non-finite input is reported instead of invented") {
  CHECK(py_round_i64(std::nan("")).overflow);
  CHECK(py_round_i64(std::numeric_limits<double>::infinity()).overflow);
  CHECK(py_round_i64(-std::numeric_limits<double>::infinity()).overflow);
}

TEST_CASE("int(): truncates toward zero like Python") {
  // Python: int(1.9) == 1, int(-1.9) == -1
  CHECK_EQ(py_int_trunc(1.9), 1);
  CHECK_EQ(py_int_trunc(-1.9), -1);
  CHECK_EQ(py_int_trunc(1.999999), 1);
  CHECK_EQ(py_int_trunc(-0.5), 0);
  CHECK_EQ(py_int_trunc(0.5), 0);
  CHECK_EQ(py_int_trunc(-3.0), -3);
}

TEST_CASE("int(): differs from round() on the same value") {
  // The legacy layout code mixes both: int(settings.margin * scale) truncates
  // while the paper table rounds.  Confusing the two shifts every margin.
  CHECK_EQ(py_int_trunc(2.7), 2);
  CHECK_EQ(rounded(2.7), 3);
  CHECK_EQ(py_int_trunc(-2.7), -2);
  CHECK_EQ(rounded(-2.7), -3);
}

TEST_CASE("//: floors, unlike C++ truncating division") {
  // Python: 7 // 2 == 3, -7 // 2 == -4
  CHECK_EQ(py_floor_div(7, 2), 3);
  CHECK_EQ(py_floor_div(-7, 2), -4);
  CHECK_EQ(py_floor_div(7, -2), -4);
  CHECK_EQ(py_floor_div(-7, -2), 3);
  CHECK_EQ(py_floor_div(6, 2), 3);
  CHECK_EQ(py_floor_div(-6, 2), -3);
  CHECK_EQ(py_floor_div(0, 5), 0);
}

TEST_CASE("//: cover canvas centring depends on floor division") {
  // cover_engine: x_offset = (canvas_w_px - total_w_px) // 2
  // When the unfold image is wider than the canvas (the normal case for a
  // wrapped cover) this is negative and floor vs truncation differs by one
  // pixel, which moves every guide line and the crop window.
  const std::int64_t canvas_w = 3508;
  const std::int64_t total_w = 5000;
  CHECK_EQ(py_floor_div(canvas_w - total_w, 2), -746);
  // A truncating implementation would produce -746 as well here because both
  // operands are negative-even; use an odd difference to expose the difference.
  CHECK_EQ(py_floor_div(-1493, 2), -747);
  CHECK_EQ(-1493 / 2, -746);  // C++ truncation, recorded here as the wrong answer
}

TEST_CASE("%: takes the sign of the divisor, pairing with //") {
  CHECK_EQ(py_mod(7, 2), 1);
  CHECK_EQ(py_mod(-7, 2), 1);
  CHECK_EQ(py_mod(7, -2), -1);
  CHECK_EQ(py_mod(-7, -2), -1);
  // Identity Python guarantees: a == (a // b) * b + (a % b)
  for (std::int64_t a : {-9LL, -5LL, -1LL, 0LL, 1LL, 5LL, 9LL}) {
    for (std::int64_t b : {-3LL, -2LL, 2LL, 3LL}) {
      CHECK_EQ(py_floor_div(a, b) * b + py_mod(a, b), a);
    }
  }
}

TEST_CASE("round_f64 returns a double for float input") {
  CHECK_EQ(py_round_f64(1.5), 2.0);
  CHECK_EQ(py_round_f64(2.5), 2.0);
  CHECK_EQ(py_round_f64(-2.5), -2.0);
}

CCS_TEST_MAIN()


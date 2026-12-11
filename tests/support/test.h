// Tiny self-registering test harness.
//
// Usage:
//     #include "test.h"
//     TEST_CASE("name") { CHECK(1 + 1 == 2); }
//
// Each binary runs its own tests and returns non-zero if any check fails, which
// is what CTest needs.  Keeping this in-tree avoids pinning a third-party test
// framework just to assert arithmetic.
#ifndef CCS_TEST_HARNESS_H_
#define CCS_TEST_HARNESS_H_

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <mutex>
#include <string>
#include <vector>

namespace ccs::test {

// Detects types that can be streamed into std::ostream.  Without this a
// CHECK_EQ on a std::vector<std::string> would fail to compile rather than
// report a readable difference, which is a bad trade when the comparison is the
// thing under test.
template <typename T, typename = void>
struct is_streamable : std::false_type {};

template <typename T>
struct is_streamable<T, std::void_t<decltype(std::declval<std::ostream&>() << std::declval<const T&>())>>
    : std::true_type {};

template <typename T>
inline constexpr bool is_streamable_v = is_streamable<T>::value;

}  // namespace ccs::test

#include <type_traits>

namespace ccs::test {

struct TestCase {
  std::string name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

// Atomic, because a test may assert from a worker thread (job callbacks, async
// completions). A plain int here is a data race that corrupts the counter and can abort the
// process through the CRT's fail-fast path -- which is exactly what happened: a 15-case
// suite died with 0xc0000409 because its job callback called CHECK concurrently with the
// main thread.
inline std::atomic<int>& failure_count() {
  static std::atomic<int> count{0};
  return count;
}

// Serialises stderr writes for the same reason: two threads interleaving a failure message
// produces unreadable output even when the count itself is correct.
inline std::mutex& report_mutex() {
  static std::mutex guard;
  return guard;
}

inline const char*& current_test() {
  static const char* name = "";
  return name;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { registry().push_back(TestCase{name, fn}); }
};

inline void report_failure(const char* file, int line, const std::string& message) {
  ++failure_count();
  std::lock_guard<std::mutex> lock(report_mutex());
  std::cerr << "  FAIL " << file << ":" << line << "  [" << current_test() << "]\n    " << message
            << "\n";
}

template <typename T>
std::string describe(const T& value) {
  if constexpr (is_streamable_v<T>) {
    std::ostringstream out;
    out << value;
    return out.str();
  } else {
    return "<value of a type without an ostream operator>";
  }
}

template <typename T>
std::string describe(const std::vector<T>& value) {
  std::ostringstream out;
  out << "[";
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (i != 0) out << ", ";
    out << describe(value[i]);
  }
  out << "]";
  return out.str();
}

inline std::string describe(const std::wstring& value) {
  std::ostringstream out;
  out << "<wstring len=" << value.size() << ">";
  return out.str();
}

inline std::string describe(bool value) { return value ? "true" : "false"; }

inline std::string describe(const std::string& value) { return "\"" + value + "\""; }

inline std::string describe(const char* value) { return value ? describe(std::string(value)) : "<null>"; }

}  // namespace ccs::test

#define CCS_TEST_CONCAT_INNER(a, b) a##b
#define CCS_TEST_CONCAT(a, b) CCS_TEST_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                       \
  static void CCS_TEST_CONCAT(ccs_test_fn_, __LINE__)();                      \
  static ::ccs::test::Registrar CCS_TEST_CONCAT(ccs_test_reg_, __LINE__)(     \
      name, &CCS_TEST_CONCAT(ccs_test_fn_, __LINE__));                        \
  static void CCS_TEST_CONCAT(ccs_test_fn_, __LINE__)()

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      ::ccs::test::report_failure(__FILE__, __LINE__, "CHECK(" #condition ")");  \
    }                                                                           \
  } while (false)

#define CHECK_EQ(actual, expected)                                              \
  do {                                                                          \
    const auto& ccs_actual = (actual);                                           \
    const auto& ccs_expected = (expected);                                       \
    if (!(ccs_actual == ccs_expected)) {                                         \
      ::ccs::test::report_failure(                                               \
          __FILE__, __LINE__,                                                    \
          std::string("CHECK_EQ(" #actual ", " #expected ")\n      actual  : ") + \
              ::ccs::test::describe(ccs_actual) + "\n      expected: " +           \
              ::ccs::test::describe(ccs_expected));                               \
    }                                                                            \
  } while (false)

#define CHECK_NE(actual, unexpected)                                            \
  do {                                                                          \
    const auto& ccs_actual = (actual);                                           \
    const auto& ccs_unexpected = (unexpected);                                   \
    if (ccs_actual == ccs_unexpected) {                                          \
      ::ccs::test::report_failure(                                               \
          __FILE__, __LINE__,                                                    \
          std::string("CHECK_NE(" #actual ", " #unexpected ") both ") +           \
              ::ccs::test::describe(ccs_actual));                                \
    }                                                                            \
  } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                 \
  do {                                                                          \
    const double ccs_actual = static_cast<double>(actual);                       \
    const double ccs_expected = static_cast<double>(expected);                   \
    const double ccs_delta = ccs_actual - ccs_expected;                          \
    if (!(ccs_delta <= (tolerance) && ccs_delta >= -(tolerance))) {               \
      ::ccs::test::report_failure(                                               \
          __FILE__, __LINE__,                                                    \
          std::string("CHECK_NEAR(" #actual ", " #expected ")\n      actual  : ") + \
              ::ccs::test::describe(ccs_actual) + "\n      expected: " +           \
              ::ccs::test::describe(ccs_expected));                               \
    }                                                                            \
  } while (false)

// Entry point shared by every test binary.
//
// `CCS_TEST_VERBOSE=1` names each case before running it. A crash (rather than a failed
// check) otherwise kills the process with no indication of which case was executing, which
// makes a native fault much harder to localise than an assertion.
#define CCS_TEST_MAIN()                                                         \
  int main(int argc, char** argv) {                                             \
    (void)argc;                                                                 \
    (void)argv;                                                                 \
    const bool verbose = std::getenv("CCS_TEST_VERBOSE") != nullptr;             \
    const auto& cases = ::ccs::test::registry();                                \
    int failed_cases = 0;                                                       \
    for (const auto& test : cases) {                                            \
      if (verbose) {                                                            \
        std::cout << "  RUN " << test.name << std::endl;                         \
      }                                                                         \
      const int before = ::ccs::test::failure_count();                          \
      ::ccs::test::current_test() = test.name.c_str();                          \
      test.fn();                                                                \
      if (::ccs::test::failure_count() != before) { ++failed_cases; }           \
    }                                                                           \
    std::cout << cases.size() - failed_cases << "/" << cases.size()             \
              << " test cases passed in " << __FILE__ << "\n";                  \
    return failed_cases == 0 ? 0 : 1;                                           \
  }

#endif  // CCS_TEST_HARNESS_H_

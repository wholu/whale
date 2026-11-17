#pragma once

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

// The build default for the wall-clock gate. `WHALE_PERF_TESTS=ON` flips it to 1;
// every other configuration keeps the timing checks out of the default run.
#ifndef WHALE_PERF_TESTS_DEFAULT
#define WHALE_PERF_TESTS_DEFAULT 0
#endif

namespace test {

using TestFunction = void (*)();

struct TestCase {
    const char* name;
    // The source file the case was declared in. `--list` prints it so a driver script can
    // map a failing case to its area and re-run that area in a fresh process; the registry
    // itself only needs the name. Kept as a raw `__FILE__` pointer, a compile-time constant.
    const char* file;
    TestFunction function;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int& failure_count() {
    static int failures = 0;
    return failures;
}

// A skipped test is not a pass. The GPU fixtures skip when no device exists;
// CI sets WHALE_REQUIRE_GPU=1 so a missing device fails the run instead of
// silently reducing coverage.
inline int& skipped_count() {
    static int skipped = 0;
    return skipped;
}

// GPU device/capability skips are the ones a GPU CI job must not ignore.
// Tooling skips (for example a shader-validator path with a space) are counted
// separately and do not fail an WHALE_REQUIRE_GPU run.
inline int& gpu_skipped_count() {
    static int skipped = 0;
    return skipped;
}

inline void report_skip(const char* name, const char* reason) {
    ++skipped_count();
    std::printf("    SKIP %s: %s\n", name, reason == nullptr ? "" : reason);
}

inline void report_gpu_skip(const char* name, const char* reason) {
    ++skipped_count();
    ++gpu_skipped_count();
    std::printf("    SKIP %s: %s\n", name, reason == nullptr ? "" : reason);
}

// For GPU skip sites that keep a formatted printf (device limits, capability
// details). The line still prints; this only makes WHALE_REQUIRE_GPU see it.
inline void count_gpu_skip() {
    ++skipped_count();
    ++gpu_skipped_count();
}

// Set from `whale_tests --update-golden`. Image tests regenerate their reference PNGs instead of
// comparing, the same convention whale_pbr uses.
inline bool& update_golden() {
    static bool value = false;
    return value;
}

// Wall-clock performance gate.
//
// Deterministic correctness assertions run in every configuration. Timing
// budgets do not: a shared machine running several lane builds cannot promise
// the quiet CPU a millisecond threshold needs, so a timing failure would report
// host load rather than a code regression. The default comes from the
// WHALE_PERF_TESTS CMake option; `--perf`, `--no-perf` and the WHALE_PERF_TESTS
// environment variable override it for one run (CLI wins over env).
inline bool& perf_enabled() {
    static bool enabled = WHALE_PERF_TESTS_DEFAULT != 0;
    return enabled;
}

// Returns true when the caller should measure and assert a timing budget.
// Otherwise it prints one explicit SKIP line: a green default run must never
// imply that the budget was checked.
inline bool perf_gate(const char* name) {
    if (perf_enabled()) {
        return true;
    }
    std::printf("    SKIP perf: %s (wall-clock gate off; use --perf or WHALE_PERF_TESTS=1)\n", name);
    // A budget that was not measured is a skip, never a silent pass.
    ++skipped_count();
    return false;
}

struct Registrar {
    Registrar(const char* name, const char* file, TestFunction function) {
        registry().push_back(TestCase{name, file, function});
    }
};

inline void report_failure(const char* expression, const char* file, int line) {
    ++failure_count();
    std::printf("    FAIL %s:%d: %s\n", file, line, expression);
}

} // namespace test

#define TEST_CASE(name)                                                                                     \
    static void name();                                                                                     \
    static ::test::Registrar test_registrar_##name(#name, __FILE__, name);                                            \
    static void name()

#define CHECK(expression)                                                                                   \
    do {                                                                                                    \
        if (!(expression)) {                                                                                \
            ::test::report_failure(#expression, __FILE__, __LINE__);                                        \
        }                                                                                                   \
    } while (false)

#define REQUIRE(expression)                                                                                 \
    do {                                                                                                    \
        if (!(expression)) {                                                                                \
            ::test::report_failure(#expression, __FILE__, __LINE__);                                        \
            return;                                                                                         \
        }                                                                                                   \
    } while (false)

#define CHECK_NEAR(actual, expected, epsilon)                                                               \
    do {                                                                                                    \
        const double check_actual = static_cast<double>(actual);                                            \
        const double check_expected = static_cast<double>(expected);                                        \
        const double check_diff = std::fabs(check_actual - check_expected);                                  \
        if (!(std::isfinite(check_diff) && std::isfinite(check_actual) &&                                    \
              std::isfinite(check_expected) && check_diff <= static_cast<double>(epsilon))) {                \
            ::test::report_failure(#actual " ~= " #expected, __FILE__, __LINE__);                           \
            std::printf("      actual=%.9f expected=%.9f\n", check_actual, check_expected);                 \
        }                                                                                                   \
    } while (false)

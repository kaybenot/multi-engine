#pragma once
// The one CHECK of the engine's tests. Every test executable is a plain main() that runs its checks and
// returns report(): no test framework, no dependencies.
//
//   #include "me/testing/Check.h"
//
//   int main() {
//       CHECK(1 + 1 == 2);
//       return me::testing::report();   // "12 checks, 0 failed", exit code 0 or 1
//   }
//
// A failed check prints its file, line and expression and the test goes on, so one run shows every failure.
#include <cstdio>

namespace me::testing {

inline int g_failures = 0;
inline int g_checks = 0;

// Prints the summary ("<suite>: N checks, M failed") and returns the exit code of main().
inline int report(const char* suite = nullptr) {
    if (suite) std::printf("%s: ", suite);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

}  // namespace me::testing

// The counters by their short names: tests print their own summaries and compare g_failures around a case.
using me::testing::g_checks;
using me::testing::g_failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++::me::testing::g_checks;                                               \
        if (!(cond)) {                                                           \
            ++::me::testing::g_failures;                                         \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

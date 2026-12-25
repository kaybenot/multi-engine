#!/usr/bin/env bash
# ===========================================================================
#  The engine and its tests under Clang's sanitizers (docs/design/sanitizers.md). Linux.
#
#    ./scripts/sanitize.sh address            memory errors, leaks and undefined behaviour (build/linux-asan)
#    ./scripts/sanitize.sh thread             data races (build/linux-tsan)
#    ./scripts/sanitize.sh thread -R engine   what follows goes to ctest: only the tests whose name matches
#
#  Needs what build.sh needs, and Clang 18+ with its runtime (Ubuntu: clang libclang-rt-18-dev llvm-18, the last one
#  for llvm-symbolizer: function names in reports). Every test runs, also after one failed; the exit code is 1 when any
#  did. Extra CMake options: ME_CMAKE_ARGS, as in build.sh.
# ===========================================================================
set -euo pipefail
cd "$(dirname "$0")/.."

KIND="${1:-}"
case "$KIND" in
    address) DIR=build/linux-asan ;;
    thread) DIR=build/linux-tsan ;;
    *) echo "usage: scripts/sanitize.sh address|thread [ctest options]"; exit 2 ;;
esac
shift

# C# that some tests load (managed_auth_tests, the editor's tools)
dotnet build managed/MultiEngine.sln -c Debug -nologo -v:minimal

export CC="${CC:-clang}" CXX="${CXX:-clang++}"
# shellcheck disable=SC2086
cmake -S . -B "$DIR" -G Ninja -DCMAKE_BUILD_TYPE=Debug -DME_SANITIZE="$KIND" -DME_BUILD_TESTS=ON ${ME_CMAKE_ARGS:-}
cmake --build "$DIR" -- -k 0

SUPP="$PWD/scripts/sanitizers"
if [ -z "${ME_SYMBOLIZER:-}" ]; then
    ME_SYMBOLIZER="$(command -v llvm-symbolizer || command -v llvm-symbolizer-18 || true)"
fi
SYM="${ME_SYMBOLIZER:+:external_symbolizer_path=$ME_SYMBOLIZER}"
export ASAN_OPTIONS="detect_leaks=1:strict_string_checks=1:detect_stack_use_after_return=1:check_initialization_order=1$SYM"
export LSAN_OPTIONS="suppressions=$SUPP/leaks.txt:print_suppressions=0"
export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1$SYM"
export TSAN_OPTIONS="suppressions=$SUPP/races.txt:second_deadlock_stack=1:history_size=4$SYM"
# Its time (14 minutes) goes to the shader compiler it starts, a program of its own that is not instrumented
SKIP=vfx_graph_tests
# .NET's own threads and generated code are not instrumented: every lock in them would be missing from the reports
if [ "$KIND" = thread ]; then
    SKIP="$SKIP|managed_auth_tests"
    # and its thread that compiles C# a second time looks like a race with itself (managed_components_tests): code compiled once
    export DOTNET_TieredCompilation=0
fi
ctest --test-dir "$DIR" --output-on-failure --timeout 900 -j "$(nproc)" -E "$SKIP" -LE "^built$" "$@"

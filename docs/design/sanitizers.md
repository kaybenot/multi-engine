# Sanitizers

The engine and its tests also run in builds that check themselves: Clang's sanitizers find memory errors, undefined
behaviour and data races while a test runs, including the ones that do not change the test's result. Such bugs show up
in games as crashes that are hard to repeat.

## 1. What runs

| Build | Finds | Folder |
|---|---|---|
| `./scripts/sanitize.sh address` | AddressSanitizer with LeakSanitizer: reads and writes outside of memory, use after free, leaks. UndefinedBehaviorSanitizer: signed overflow, misaligned or null access, invalid casts, ... | `build/linux-asan` |
| `./scripts/sanitize.sh thread` | ThreadSanitizer: data races, lock order that can deadlock, wrong use of mutexes | `build/linux-tsan` |

The two can't be one build. Each is a Debug build (assertions on) of everything with `-O1`, third-party sources
included (`ME_SANITIZE` in CMake, `cmake/Sanitizers.cmake`): ThreadSanitizer has to see every lock and atomic of the
process. The script runs the tests through `ctest`; options after the name go to it (`-R engine`). A report fails its
test, also when the test's own checks pass.

CI runs both in the `sanitizers` job on Linux for every pull request and every push to `main`.

## 2. What does not run

- **The GPU tests and the editor's window.** They need a Vulkan driver, and the one in CI (lavapipe) is not
  instrumented. The normal Linux job runs the editor's self-tests.
- **`managed_auth_tests` with ThreadSanitizer.** .NET's own threads and generated code are not instrumented. With
  AddressSanitizer it runs.
- **.NET's second compilation with ThreadSanitizer** (`DOTNET_TieredCompilation=0`). The thread that does it frees and
  allocates under locks ThreadSanitizer cannot see, which now and then was reported as a race in `managed_components_tests`.
- **`vfx_graph_tests`.** It spends 14 minutes in the shader compiler, a separate program without instrumentation.
- **Windows and macOS code.** Sanitizers run on Linux only; platform code behind `_WIN32` and `__APPLE__` is not
  checked.

## 3. Suppressions

`scripts/sanitizers/races.txt` and `leaks.txt` list what is ignored, each entry with its reason. They are for
third-party code without sanitizer support (Steam Audio, Open Image Denoise with oneTBB, and .NET's runtime are prebuilt libraries), not for the engine: a finding in the
engine gets fixed. `ignore.txt` is Clang's list for the compiler: undefined behaviour in third-party sources is not
reported.

## 4. Reading a report

`WARNING: ThreadSanitizer: data race` shows both accesses with their stacks and where the threads were started.
`As if synchronized via sleep` in it means the order held only because of timing. An AddressSanitizer report ends the
program at once, so one test shows one memory error per run.

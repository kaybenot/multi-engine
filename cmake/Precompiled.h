// The engine's precompiled header (ME_PRECOMPILED_HEADERS, see CMakeLists.txt): the standard library headers and
// third-party headers most files include, parsed once per target instead of once per source file.
//
// Only headers that do not change while the engine is being worked on belong here: an edit to a file listed here
// recompiles every target. The engine's own headers stay out, and so does anything that depends on macros a source
// file defines first (<windows.h> with NOMINMAX, <imgui.h> with its configuration).
//
// The code must not rely on this file: builds without it (CI, ME_PRECOMPILED_HEADERS=OFF, packages built against the
// SDK) compile every file with only the includes it names.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// nlohmann/json: more than half of the engine's source files reach it through the core's headers (Scene.h,
// ProjectSettings.h, Package.h). Targets without it on their include path (small tools) skip it.
#if __has_include(<nlohmann/json.hpp>)
#include <nlohmann/json.hpp>
#endif

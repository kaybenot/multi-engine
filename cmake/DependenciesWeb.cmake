# Third-party libraries of the browser build (Emscripten): only what the web probe of the renderer
# needs (packages/me.graphics.webgpu/web). Pinned like the desktop ones (Dependencies.cmake,
# DependenciesCore.cmake); downloaded once into the build folder.
include(FetchContent)
set(FETCHCONTENT_QUIET OFF)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# --- nlohmann/json (as in DependenciesCore.cmake) ------------------------------------------------
FetchContent_Declare(nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz)
FetchContent_MakeAvailable(nlohmann_json)

# --- Dear ImGui (as in Dependencies.cmake; compiled into the probe) --------------------------------
FetchContent_Declare(imgui URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.0-docking.tar.gz SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(imgui)

# --- Emdawnwebgpu: webgpu.h on top of the browser's WebGPU, from the same Dawn release as the desktop
# backend (Dependencies.cmake), so the C API is the same. Used as an Emscripten port:
# em++ --use-port=${emdawnwebgpu_SOURCE_DIR}/emdawnwebgpu.port.py
set(ME_DAWN_RELEASE v20261113.214538)
FetchContent_Declare(emdawnwebgpu
    URL https://github.com/google/dawn/releases/download/${ME_DAWN_RELEASE}/emdawnwebgpu_pkg-${ME_DAWN_RELEASE}.zip
    URL_HASH SHA256=dde49956462cede6b2dfae74daf22479056e05035ca8283b03f9b725c1c41982
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(emdawnwebgpu)

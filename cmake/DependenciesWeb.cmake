# Third-party libraries of the web build's graphics (Emscripten, cmake/Web.cmake): what Dependencies.cmake gives the
# desktop, for a browser. Pinned like the desktop ones; downloaded once into the build folder.

# --- SDL3: the canvas, input, gamepads (Emscripten backend). The same release as the desktop, compiled from source
# as a static library (the module is one file; Emscripten's own sdl3 port has another version).
FetchContent_Declare(SDL3 URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.20.tar.gz)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_PTHREADS OFF CACHE BOOL "" FORCE)  # no threads in the web build
FetchContent_MakeAvailable(SDL3)

# --- Dear ImGui (the same release as the desktop): the game client's overlays and debug windows. Static; no ImGuizmo
# and no test engine hooks (editor only).
me_fetch_sources(imgui https://github.com/ocornut/imgui/archive/refs/tags/v1.93.0-docking.tar.gz)
add_library(me_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp)
set_target_properties(me_imgui PROPERTIES OUTPUT_NAME imgui)
target_include_directories(me_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(me_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_IMPL_API= IMGUI_API=)
add_library(MultiEngine::imgui ALIAS me_imgui)

# --- Emdawnwebgpu: webgpu.h on top of the browser's WebGPU, from the same Dawn release as the desktop backend
# (Dependencies.cmake), so the C API is the same. An Emscripten port: its flags go to every file that includes
# webgpu.h and to the link (the port's JavaScript library).
set(ME_DAWN_RELEASE v20261113.214538)
FetchContent_Declare(emdawnwebgpu
    URL https://github.com/google/dawn/releases/download/${ME_DAWN_RELEASE}/emdawnwebgpu_pkg-${ME_DAWN_RELEASE}.zip
    URL_HASH SHA256=dde49956462cede6b2dfae74daf22479056e05035ca8283b03f9b725c1c41982
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(emdawnwebgpu)
add_library(me_dawn INTERFACE)
target_compile_options(me_dawn INTERFACE --use-port=${emdawnwebgpu_SOURCE_DIR}/emdawnwebgpu.port.py)
target_link_options(me_dawn INTERFACE --use-port=${emdawnwebgpu_SOURCE_DIR}/emdawnwebgpu.port.py)
add_library(MultiEngine::dawn ALIAS me_dawn)

# --- Slang: compiles the shaders to WGSL on the machine that builds
include(${CMAKE_CURRENT_LIST_DIR}/DependenciesSlang.cmake)

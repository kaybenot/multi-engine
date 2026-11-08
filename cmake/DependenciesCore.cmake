# Libraries the engine core needs (also the dedicated server).
include(FetchContent)
set(FETCHCONTENT_QUIET OFF)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# Helper: download only (no add_subdirectory) - for header-only libs or ones we compile ourselves.
macro(me_fetch_sources name url)
    FetchContent_Declare(${name} URL ${url} SOURCE_SUBDIR __no_cmake__)
    FetchContent_MakeAvailable(${name})
endmacro()

# --- nlohmann/json: scenes, prefabs, project files, .meta files ----------------------------
FetchContent_Declare(nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz)
FetchContent_MakeAvailable(nlohmann_json)

# --- ENet: UDP transport for the game server and client (reliable + unreliable channels) ----
FetchContent_Declare(enet
    URL https://github.com/lsalzman/enet/archive/refs/tags/v1.3.18.tar.gz
    URL_HASH SHA256=28603c895f9ed24a846478180ee72c7376b39b4bb1287b73877e5eae7d96b0dd
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(enet)
add_library(me_enet STATIC
    ${enet_SOURCE_DIR}/callbacks.c ${enet_SOURCE_DIR}/compress.c ${enet_SOURCE_DIR}/host.c
    ${enet_SOURCE_DIR}/list.c ${enet_SOURCE_DIR}/packet.c ${enet_SOURCE_DIR}/peer.c
    ${enet_SOURCE_DIR}/protocol.c ${enet_SOURCE_DIR}/unix.c ${enet_SOURCE_DIR}/win32.c)
target_include_directories(me_enet PUBLIC ${enet_SOURCE_DIR}/include)
if(WIN32)
    target_link_libraries(me_enet PUBLIC ws2_32 winmm)
    target_compile_definitions(me_enet PRIVATE _WINSOCK_DEPRECATED_NO_WARNINGS _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_definitions(me_enet PRIVATE HAS_SOCKLEN_T=1)
endif()

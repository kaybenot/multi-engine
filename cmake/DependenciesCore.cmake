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

# --- zstd: compression of content packages (.mepak, me/core/ContentPackage.h) --------------
# Compiled from its sources into a static library inside me.core (its own CMake project is not used).
# ZSTD_DISABLE_ASM: one code path for MSVC and GCC/Clang (the assembly Huffman decoder is x64 GCC only).
FetchContent_Declare(zstd
    URL https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
    URL_HASH SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(zstd)
file(GLOB me_zstd_sources ${zstd_SOURCE_DIR}/lib/common/*.c ${zstd_SOURCE_DIR}/lib/compress/*.c ${zstd_SOURCE_DIR}/lib/decompress/*.c)
add_library(me_zstd STATIC ${me_zstd_sources})
target_include_directories(me_zstd PUBLIC ${zstd_SOURCE_DIR}/lib ${zstd_SOURCE_DIR}/lib/common)
target_compile_definitions(me_zstd PUBLIC ZSTD_DISABLE_ASM)
# hidden on ELF platforms (only me.core uses it), position independent for the shared me.core
set_target_properties(me_zstd PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(me_zstd PRIVATE /w)
else()
    target_compile_options(me_zstd PRIVATE -w)
endif()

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
    target_compile_definitions(me_enet PRIVATE _WINSOCK_DEPRECATED_NO_WARNINGS)
    # ENet's win32.h defines _CRT_SECURE_NO_WARNINGS itself; C5287: its enum | enum flags (third-party code)
    target_compile_options(me_enet PRIVATE $<$<C_COMPILER_ID:MSVC>:/wd5287>)
else()
    target_compile_definitions(me_enet PRIVATE HAS_SOCKLEN_T=1)
endif()

# --- Jolt Physics: rigid bodies, collisions, character controller (server and client) -------
# Only the CPU physics library: no GPU compute, debug renderer, profiler or object streams.
# CROSS_PLATFORM_DETERMINISTIC: the same inputs give the same results on every machine, which
# keeps client-side prediction of the player's character in step with the server.
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)  # same CRT as the rest of the engine
set(CROSS_PLATFORM_DETERMINISTIC ON CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
set(GENERATE_DEBUG_SYMBOLS OFF CACHE BOOL "" FORCE)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE OFF CACHE BOOL "" FORCE)
set(JPH_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)  # the engine uses RTTI and derives from Jolt classes
# Double precision positions (JPH_DOUBLE_PRECISION) for worlds tens of kilometers wide: physics far
# from the origin keeps millimeters. Off: the engine's positions are floats (Vec3), the renderer is
# camera-relative (SceneRenderer), and 1-2 km maps do not need it. The conversions in
# JoltPhysicsWorld.cpp are written for both (not built that way yet); turning it on changes Jolt's ABI, so rebuild everything.
option(ME_PHYSICS_DOUBLE_PRECISION "Jolt Physics with double precision positions (JPH_DOUBLE_PRECISION)" OFF)
set(DOUBLE_PRECISION ${ME_PHYSICS_DOUBLE_PRECISION} CACHE BOOL "" FORCE)
FetchContent_Declare(jolt
    URL https://github.com/jrouwe/JoltPhysics/archive/refs/tags/v5.6.0.tar.gz
    SOURCE_SUBDIR Build)
FetchContent_MakeAvailable(jolt)

# --- Recast & Detour: navigation meshes (package me.navigation; server, client and editor) -------
# zlib license. Recast builds the meshes (the editor's bake, tile rebuilds of dynamic obstacles),
# Detour holds them and answers queries (paths, nearest points, rays), DetourTileCache rebuilds tiles
# around obstacles. DetourCrowd is not used, except its free corridor functions (dtMergeCorridor*).
# Static and position independent: compiled into me.navigation only, never into the core.
FetchContent_Declare(recastnavigation
    URL https://github.com/recastnavigation/recastnavigation/archive/refs/tags/v1.6.0.tar.gz
    URL_HASH SHA256=d48ca0121962fa0639502c0f56c4e3ae72f98e55d88727225444f500775c0074
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(recastnavigation)
set(_rn ${recastnavigation_SOURCE_DIR})
add_library(me_recast STATIC
    ${_rn}/Recast/Source/Recast.cpp ${_rn}/Recast/Source/RecastAlloc.cpp ${_rn}/Recast/Source/RecastArea.cpp
    ${_rn}/Recast/Source/RecastAssert.cpp ${_rn}/Recast/Source/RecastContour.cpp ${_rn}/Recast/Source/RecastFilter.cpp
    ${_rn}/Recast/Source/RecastLayers.cpp ${_rn}/Recast/Source/RecastMesh.cpp ${_rn}/Recast/Source/RecastMeshDetail.cpp
    ${_rn}/Recast/Source/RecastRasterization.cpp ${_rn}/Recast/Source/RecastRegion.cpp
    ${_rn}/Detour/Source/DetourAlloc.cpp ${_rn}/Detour/Source/DetourAssert.cpp ${_rn}/Detour/Source/DetourCommon.cpp
    ${_rn}/Detour/Source/DetourNavMesh.cpp ${_rn}/Detour/Source/DetourNavMeshBuilder.cpp
    ${_rn}/Detour/Source/DetourNavMeshQuery.cpp ${_rn}/Detour/Source/DetourNode.cpp
    ${_rn}/DetourTileCache/Source/DetourTileCache.cpp ${_rn}/DetourTileCache/Source/DetourTileCacheBuilder.cpp
    ${_rn}/DetourCrowd/Source/DetourPathCorridor.cpp)
target_include_directories(me_recast SYSTEM PUBLIC ${_rn}/Recast/Include ${_rn}/Detour/Include ${_rn}/DetourTileCache/Include ${_rn}/DetourCrowd/Include)
# 64-bit polygon references (maps of 4 x 4 km have more tiles than 32-bit references allow) and a
# virtual query filter (per-instance filters: area masks, switched off polygons). Every user of the
# headers must see the same definitions: they are PUBLIC.
target_compile_definitions(me_recast PUBLIC DT_POLYREF64 DT_VIRTUAL_QUERYFILTER)
set_target_properties(me_recast PROPERTIES POSITION_INDEPENDENT_CODE ON)

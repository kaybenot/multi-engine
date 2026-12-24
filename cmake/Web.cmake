# The web build (docs/design/web-builds.md): the engine compiled with Emscripten into WebAssembly for the game client in
# a browser. Configured with emcmake (build.bat web / ./build.sh web):
#
#   emcmake cmake -S . -B build/web -G Ninja -DCMAKE_BUILD_TYPE=Release
#
# What differs from a desktop build (set here and in the top-level CMakeLists.txt):
#  - the core and the packages are static libraries; an executable links them all (me_link_packages), there is no
#    dlopen in a browser;
#  - packages whose package.json "platforms" leave out "web" are skipped (the UDP transport, Steam Audio, ...), and
#    no editor libraries are built;
#  - graphics: WebGPU only (the browser's, through emdawnwebgpu), WGSL shaders only, no Vulkan;
#  - no threads (no SharedArrayBuffer, so the page needs no COOP / COEP headers): JobSystem runs jobs where they are
#    handed in;
#  - the Emscripten version is the one of the .NET WebAssembly workload: C# runs in the same module (one memory:
#    C# reads components straight from the engine's memory), and every object file of a module must come from the
#    same compiler and use the same exception and setjmp model.

# The .NET wasm workload of .NET 11 (wasm-tools) is built with this Emscripten. Another version builds, but its objects cannot be linked with the .NET runtime.
set(ME_EMSCRIPTEN_VERSION 6.0.2)
if(NOT EMSCRIPTEN_VERSION AND DEFINED ENV{EMSDK})
    file(READ "$ENV{EMSDK}/upstream/emscripten/emscripten-version.txt" _em_version_text)
    string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" EMSCRIPTEN_VERSION "${_em_version_text}")
endif()
if(NOT EMSCRIPTEN_VERSION)
    execute_process(COMMAND ${CMAKE_C_COMPILER} --version OUTPUT_VARIABLE _em_version_text ERROR_QUIET)
    string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" EMSCRIPTEN_VERSION "${_em_version_text}")
endif()
if(EMSCRIPTEN_VERSION AND NOT EMSCRIPTEN_VERSION VERSION_EQUAL ME_EMSCRIPTEN_VERSION)
    message(WARNING "Emscripten ${EMSCRIPTEN_VERSION}: the web build is pinned to ${ME_EMSCRIPTEN_VERSION} (the .NET WebAssembly "
        "workload's). Other versions may build, but C# cannot be linked into the module "
        "(emsdk install ${ME_EMSCRIPTEN_VERSION} && emsdk activate ${ME_EMSCRIPTEN_VERSION})")
endif()

# What the web build has. The server, the editor and its tools stay on the desktop.
set(ME_WITH_WEBGPU ON CACHE BOOL "" FORCE)
# C#: the browser's .NET runtime starts first and hosts the engine (DotNetHost.cpp, docs/design/web-builds.md); the
# engine's static libraries are linked into the .NET module by the game's web project (templates/web).
set(ME_WITH_DOTNET ON CACHE BOOL "" FORCE)
set(ME_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
# Jolt Physics: its SSE code translated to WebAssembly SIMD (Emscripten maps the SSE 4.2 intrinsics)
set(USE_WASM_SIMD ON CACHE BOOL "" FORCE)

# The same code generation as the .NET runtime (Microsoft.NETCore.App.Runtime.Mono.browser-wasm: emcc-default.rsp):
# WebAssembly exceptions (the standard instructions, as .NET 11: a browser refuses a module that mixes them with the
# older ones, Emscripten's default) and setjmp / longjmp, SIMD.
set(ME_WEB_FLAGS -fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -sSUPPORT_LONGJMP=wasm -msimd128)
# ME_WEB_THREADS: the engine with threads (me::kThreads), for pages with COOP / COEP headers (./build.sh web-threads)
option(ME_WEB_THREADS "The web build with threads (shared memory)" OFF)
if(ME_WEB_THREADS)
    list(APPEND ME_WEB_FLAGS -pthread)
endif()
add_compile_options(${ME_WEB_FLAGS})
add_link_options(${ME_WEB_FLAGS})
# Executables: a growing memory. GROWABLE_ARRAYBUFFERS=0: Emscripten 6's growable views break TextDecoder in
# Chromium ("The provided ArrayBuffer value must not be resizable": every UTF8ToString).
add_link_options(-sALLOW_MEMORY_GROWTH=1 -sGROWABLE_ARRAYBUFFERS=0 -sSTACK_SIZE=1048576)

# The tests' Node.js (tests/CMakeLists.txt). Version 24 (emsdk's) has the standard exception instructions behind a flag;
# a newer one may not know the flag any more
set(ME_WEB_NODE node)
execute_process(COMMAND node --experimental-wasm-exnref --version RESULT_VARIABLE _me_node_exnref OUTPUT_QUIET ERROR_QUIET)
if(_me_node_exnref EQUAL 0)
    list(APPEND ME_WEB_NODE --experimental-wasm-exnref)
endif()

# Tests and tools of the web build run in Node.js (ctest, or node --experimental-wasm-exnref <test>.js) with the real file system (NODERAWFS):
# they read the engine's packages/ and write temporary folders like on the desktop.
function(me_web_node_executable target)
    target_link_options(${target} PRIVATE -sNODERAWFS=1 -sENVIRONMENT=node -sEXIT_RUNTIME=1 -sEXCEPTION_STACK_TRACES=1 --profiling-funcs)
    if(ME_WEB_THREADS)  # main() on a thread of its own, as in the page: file access of every thread goes through the first one, which must not be busy
        target_link_options(${target} PRIVATE -sPROXY_TO_PTHREAD=1 -sPTHREAD_POOL_SIZE=8)
    endif()
endfunction()

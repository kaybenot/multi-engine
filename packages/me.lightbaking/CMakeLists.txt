# Package me.lightbaking: the scene of a map as light travels through it, for whatever bakes light (docs/design/light-baking.md).
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

# --- Open Image Denoise (prebuilt, Apache-2.0): takes the noise out of lightmaps, in the editor only -------------
# Only its processor part is used: the ones for graphics cards need 40 MB more, and denoising is the short part of a bake.
set(ME_OIDN_VERSION 2.5.1)
set(_oidn_archive "")
if(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|x86_64)$")
    set(_oidn_archive x64.windows.zip)
    set(_oidn_hash f11f91bc072a5e3a564515724cb72ab8fcfbc445c84a84c197ff9b16cc01396f)
    set(_oidn_files bin/OpenImageDenoise.dll bin/OpenImageDenoise_core.dll bin/OpenImageDenoise_device_cpu.dll bin/tbb12.dll)
elseif(APPLE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
        set(_oidn_archive arm64.macos.tar.gz)
        set(_oidn_hash 98e0aca8e7ab69e9f4f0191582a500fd8b0d9085d68662f18ab6469e934a6efd)
    else()
        set(_oidn_archive x86_64.macos.tar.gz)
        set(_oidn_hash a4341639005a33ce0d944bd7c771ce34de1465be7eb3189b7c3b5b0064429832)
    endif()
    set(_oidn_files lib/libOpenImageDenoise.2.dylib lib/libOpenImageDenoise_core.${ME_OIDN_VERSION}.dylib
        lib/libOpenImageDenoise_device_cpu.${ME_OIDN_VERSION}.dylib lib/libtbb.12.dylib)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    set(_oidn_archive x86_64.linux.tar.gz)
    set(_oidn_hash 743c3e2aff8c220d5d70fe6cb970fb3d36f2702d2693c61d1d148e404cf37cd6)
    set(_oidn_files lib/libOpenImageDenoise.so.2 lib/libOpenImageDenoise_core.so.${ME_OIDN_VERSION}
        lib/libOpenImageDenoise_device_cpu.so.${ME_OIDN_VERSION} lib/libtbb.so.12)
endif()

if(_oidn_archive)
    include(FetchContent)
    FetchContent_Declare(oidn
        URL https://github.com/RenderKit/oidn/releases/download/v${ME_OIDN_VERSION}/oidn-${ME_OIDN_VERSION}.${_oidn_archive}
        URL_HASH SHA256=${_oidn_hash}
        SOURCE_SUBDIR __no_cmake__)
    FetchContent_MakeAvailable(oidn)
    # A folder of its own, named lib: the libraries look for each other in ../lib. OidnDenoiser.cpp loads them when needed.
    file(MAKE_DIRECTORY ${ME_BIN_DIR}/oidn/lib)
    foreach(_file IN LISTS _oidn_files)
        get_filename_component(_name ${_file} NAME)
        file(REAL_PATH ${oidn_SOURCE_DIR}/${_file} _real)  # (some are links to a file with the full version)
        configure_file(${_real} ${ME_BIN_DIR}/oidn/lib/${_name} COPYONLY)
        install(FILES ${_real} DESTINATION bin/oidn/lib RENAME ${_name})
    endforeach()
    # the notices of what is built into it (oneTBB, oneDNN); its own license: cmake/Sdk.cmake
    install(DIRECTORY ${oidn_SOURCE_DIR}/doc/ DESTINATION licenses/oidn FILES_MATCHING PATTERN "third-party-programs*.txt" PATTERN "LICENSE.txt")
    set(_oidn_editor
        EDITOR_TARGET me_lightbaking_editor
        EDITOR_SOURCES editor/LightBakingEditor.cpp
        EDITOR_LINK me_oidn_denoiser
        EDITOR_FACTORY createLightBakingEditor)
    add_library(me_oidn_headers INTERFACE)
    target_include_directories(me_oidn_headers SYSTEM INTERFACE ${oidn_SOURCE_DIR}/include)
endif()

me_add_package(
    TARGET me_lightbaking
    SOURCES src/BakeScene.cpp src/Denoise.cpp src/LiveScene.cpp src/LightBakingPackage.cpp
    RUNTIME_FACTORY createLightBakingPackage
    ${_oidn_editor})

# A library of its own: whoever bakes has it, also in projects where this package is switched off.
if(_oidn_archive)
    add_library(me_oidn_denoiser STATIC editor/OidnDenoiser.cpp)
    target_include_directories(me_oidn_denoiser PUBLIC editor)
    target_link_libraries(me_oidn_denoiser PUBLIC me_lightbaking PRIVATE me_oidn_headers)
    set_target_properties(me_oidn_denoiser PROPERTIES POSITION_INDEPENDENT_CODE ON)
    me_warnings(me_oidn_denoiser)
endif()

if(ME_BUILD_TESTS)
    add_executable(lightbaking_tests tests/BakeSceneTests.cpp tests/LiveSceneTests.cpp tests/PackageGeometryTests.cpp)
    target_link_libraries(lightbaking_tests PRIVATE me_lightbaking me_terrain me_vegetation me_splines)
    target_compile_definitions(lightbaking_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    me_warnings(lightbaking_tests)
    add_test(NAME lightbaking_tests COMMAND lightbaking_tests)
    if(_oidn_archive)
        add_executable(denoise_tests tests/DenoiseTests.cpp)
        target_link_libraries(denoise_tests PRIVATE me_oidn_denoiser)
        me_warnings(denoise_tests)
        add_test(NAME denoise_tests COMMAND denoise_tests)
    endif()
endif()

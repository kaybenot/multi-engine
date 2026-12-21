# zstd: compression of content packages (.mepak, me/core/ContentPackage.h). Included by DependenciesCore.cmake
# and by the web probe (packages/me.graphics.webgpu/web), which compiles core sources itself.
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

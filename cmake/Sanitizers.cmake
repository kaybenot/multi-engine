# Compiler and linker flags of a sanitizer build (ME_SANITIZE, see docs/design/sanitizers.md). Included before any
# target exists, so third-party sources get them too: ThreadSanitizer needs every lock and atomic in the process
# instrumented, or it reports races that are none.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR MSVC)
    message(FATAL_ERROR "ME_SANITIZE needs Clang (CC=clang CXX=clang++), this is ${CMAKE_CXX_COMPILER_ID}")
endif()
if(ME_SANITIZE STREQUAL "address")
    # A program goes on after undefined behaviour unless UBSAN_OPTIONS has halt_on_error=1, as in scripts/sanitize.sh.
    set(_me_sanitize_flags -fsanitize=address,undefined)
    add_compile_options(-fsanitize-ignorelist=${CMAKE_CURRENT_LIST_DIR}/../scripts/sanitizers/ignore.txt)
elseif(ME_SANITIZE STREQUAL "thread")
    set(_me_sanitize_flags -fsanitize=thread)
else()
    message(FATAL_ERROR "ME_SANITIZE is \"${ME_SANITIZE}\": use address or thread")
endif()
# -O1: several times faster than -O0 with the same reports; line tables are enough for the stacks in them.
add_compile_options(${_me_sanitize_flags} -O1 -gline-tables-only -fno-omit-frame-pointer)
add_link_options(${_me_sanitize_flags})
# Clang links the sanitizer's runtime into executables only, a shared library finds it there when it is loaded:
# SDL must not ask the linker for libraries without undefined symbols.
set(LINKER_SUPPORTS_WL_NO_UNDEFINED OFF CACHE INTERNAL "off in sanitizer builds (cmake/Sanitizers.cmake)")

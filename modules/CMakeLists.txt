# Engine modules: every sub-folder with a module.json is one (see cmake/Modules.cmake).
# A module that cannot be built in this configuration returns early from its CMakeLists.txt
# (e.g. the renderer without ME_BUILD_GRAPHICS) and is then simply not part of the build.
file(GLOB children LIST_DIRECTORIES true RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/*)
list(SORT children)
foreach(child IN LISTS children)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${child}/module.json AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${child}/CMakeLists.txt)
        add_subdirectory(${child})
    endif()
endforeach()

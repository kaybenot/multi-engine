# Renderer module: Vulkan 1.3 renderer + window/UI shell (me_render). Only the game client and
# the editor link it - the dedicated server never does.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

# Vulkan Memory Allocator implementation (third-party code: no strict warnings)
add_library(me_vma STATIC src/VmaImpl.cpp)
target_include_directories(me_vma PUBLIC ${vma_SOURCE_DIR}/include)
target_link_libraries(me_vma PUBLIC me_volk)

add_library(me_render STATIC
    src/VulkanContext.cpp
    src/SceneRenderer.cpp
    src/ClusteredForward.cpp
    src/Shadows.cpp
    src/AppWindow.cpp
    src/WorldView.cpp
)
target_include_directories(me_render PUBLIC include)
target_link_libraries(me_render PUBLIC me_engine me_vma me_volk me_imgui SDL3::SDL3-static)
me_warnings(me_render)

# --- shaders -> one SPIR-V file per entry point: the grid (scene.slang) and the default
# material (default.slang, built on the shader library in shaders/lib that shader graphs use too)
set(ME_SHADER_OUTPUT_DIR ${CMAKE_BINARY_DIR}/shaders CACHE INTERNAL "")
set(ME_SHADER_LIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders/lib CACHE INTERNAL "")
file(GLOB _shader_lib CONFIGURE_DEPENDS ${ME_SHADER_LIB_DIR}/*.slang)
set(_spv_outputs)
foreach(entry scene:gridVS:vertex scene:gridPS:fragment default:vsMain:vertex default:psMain:fragment)
    string(REPLACE ":" ";" _parts ${entry})
    list(GET _parts 0 _file)
    list(GET _parts 1 _entry)
    list(GET _parts 2 _stage)
    set(_src ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_file}.slang)
    set(_out ${ME_SHADER_OUTPUT_DIR}/${_file}.${_entry}.spv)
    add_custom_command(
        OUTPUT ${_out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${ME_SHADER_OUTPUT_DIR}
        COMMAND ${ME_SLANGC} ${_src} -I ${ME_SHADER_LIB_DIR} -target spirv -fvk-use-entrypoint-name -entry ${_entry} -stage ${_stage} -o ${_out}
        DEPENDS ${_src} ${_shader_lib}
        COMMENT "slangc ${_file}.slang (${_entry})"
        VERBATIM)
    list(APPEND _spv_outputs ${_out})
endforeach()
add_custom_target(me_shaders DEPENDS ${_spv_outputs})
add_dependencies(me_render me_shaders)

# CPU parts of the renderer that need no GPU (shadow planning)
if(ME_BUILD_TESTS)
    add_executable(render_tests tests/RenderTests.cpp)
    target_include_directories(render_tests PRIVATE src)
    target_link_libraries(render_tests PRIVATE me_render)
    target_compile_definitions(render_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    add_dependencies(render_tests me_shaders)
    me_warnings(render_tests)
    add_test(NAME render_tests COMMAND render_tests)
endif()

me_register_module(RUNTIME_TARGET me_render)

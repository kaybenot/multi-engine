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
    src/AppWindow.cpp
    src/WorldView.cpp
)
target_include_directories(me_render PUBLIC include)
target_link_libraries(me_render PUBLIC me_engine me_vma me_volk me_imgui SDL3::SDL3-static)
me_warnings(me_render)

# --- shaders: scene.slang -> one SPIR-V file per entry point
set(ME_SHADER_OUTPUT_DIR ${CMAKE_BINARY_DIR}/shaders CACHE INTERNAL "")
set(_scene ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene.slang)
set(_spv_outputs)
foreach(entry_stage meshVS:vertex meshPS:fragment gridVS:vertex gridPS:fragment)
    string(REPLACE ":" ";" _pair ${entry_stage})
    list(GET _pair 0 _entry)
    list(GET _pair 1 _stage)
    set(_out ${ME_SHADER_OUTPUT_DIR}/scene.${_entry}.spv)
    add_custom_command(
        OUTPUT ${_out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${ME_SHADER_OUTPUT_DIR}
        COMMAND ${ME_SLANGC} ${_scene} -target spirv -fvk-use-entrypoint-name -entry ${_entry} -stage ${_stage} -o ${_out}
        DEPENDS ${_scene}
        COMMENT "slangc scene.slang (${_entry})"
        VERBATIM)
    list(APPEND _spv_outputs ${_out})
endforeach()
add_custom_target(me_shaders DEPENDS ${_spv_outputs})
add_dependencies(me_render me_shaders)

me_register_module(RUNTIME_TARGET me_render)

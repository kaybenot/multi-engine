# Package me.lightmaps: light baked into textures over the still parts of a map (docs/design/lightmaps.md). The component and
# the file format everywhere; builds with graphics also draw with them (render/).
me_add_package(
    TARGET me_lightmaps
    SOURCES src/LightmapComponents.cpp src/LightmapFile.cpp src/LightmapsPackage.cpp
    RUNTIME_FACTORY createLightmapsPackage
    EDITOR_TARGET me_lightmaps_editor
    EDITOR_SOURCES editor/LightmapsEditor.cpp
    EDITOR_LINK me_lightmap_baker me_mesh_unwrap
    EDITOR_FACTORY createLightmapsEditor)
me_add_package_rendering(
    TARGET me_lightmaps
    DEFINE ME_LIGHTMAPS_RENDERING
    SOURCES render/LightmapRendering.cpp)

# The baker (editor/LightmapBaker.h): a static library without UI, for the editor's window and the tests.
if(ME_BUILD_GRAPHICS AND TARGET me_texture_compression)
    add_library(me_lightmap_baker STATIC editor/LightmapLayout.cpp editor/LightmapBaker.cpp)
    target_include_directories(me_lightmap_baker PUBLIC editor)
    target_link_libraries(me_lightmap_baker PUBLIC me_lightmaps me_lightbaking PRIVATE me_texture_compression)
    set_target_properties(me_lightmap_baker PROPERTIES POSITION_INDEPENDENT_CODE ON)
    me_warnings(me_lightmap_baker)
    # the denoiser, on platforms that have a build of it
    target_link_libraries(me_lightmap_baker PUBLIC $<$<TARGET_EXISTS:me_oidn_denoiser>:me_oidn_denoiser>)
    target_compile_definitions(me_lightmap_baker PUBLIC $<$<TARGET_EXISTS:me_oidn_denoiser>:ME_LIGHTMAPS_DENOISER>)
    if(ME_BUILD_TESTS)
        add_executable(lightmap_tests tests/LightmapTests.cpp)
        target_include_directories(lightmap_tests PRIVATE ${PROJECT_SOURCE_DIR}/packages/me.render.deferred/src)
        target_link_libraries(lightmap_tests PRIVATE me_lightmap_baker me_render me_render_deferred)
        target_compile_definitions(lightmap_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
        me_warnings(lightmap_tests)
        add_test(NAME lightmap_tests COMMAND lightmap_tests)
    endif()
endif()

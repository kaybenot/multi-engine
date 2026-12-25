# Package me.rendering: rendering data shared by every process (components, mesh and material
# formats, rendering settings). No graphics code: the dedicated server links it too.
me_add_package(
    TARGET me_rendering
    SOURCES
        src/Mesh.cpp
        src/MeshLods.cpp
        src/Foliage.cpp
        src/RenderingAssets.cpp
        src/VfxEffect.cpp
        src/Material.cpp
        src/ShaderTrace.cpp
        src/RenderComponents.cpp
        src/SkinnedPose.cpp
        src/DeformedMesh.cpp
        src/RenderingSettings.cpp
        src/Environment.cpp
        src/RenderingExports.cpp
        src/RenderingPackage.cpp
    RUNTIME_FACTORY createRenderingPackage
    EDITOR_TARGET me_rendering_editor
    EDITOR_SOURCES editor/RenderingEditor.cpp
    EDITOR_FACTORY createRenderingEditor)

# Simplified copies of meshes (me/assets/MeshLods.h): the importers make them, and games for the meshes they make in code.
target_link_libraries(me_rendering PRIVATE me_meshoptimizer)

if(ME_BUILD_TESTS)
    add_executable(mesh_lod_tests tests/MeshLodTests.cpp)
    target_link_libraries(mesh_lod_tests PRIVATE me_rendering)
    me_warnings(mesh_lod_tests)
    add_test(NAME mesh_lod_tests COMMAND mesh_lod_tests)
    if(NOT ME_PLATFORM_WEB)
        add_executable(runtime_mesh_tests tests/RuntimeMeshTests.cpp)
        target_link_libraries(runtime_mesh_tests PRIVATE me_core me_rendering)
        me_warnings(runtime_mesh_tests)
        add_test(NAME runtime_mesh_tests COMMAND runtime_mesh_tests)
    endif()
endif()

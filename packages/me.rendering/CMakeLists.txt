# Package me.rendering: rendering data shared by every process (components, mesh and material
# formats, rendering settings). No graphics code: the dedicated server links it too.
me_add_package(
    TARGET me_rendering
    SOURCES
        src/Mesh.cpp
        src/BakeGeometry.cpp
        src/MeshLods.cpp
        src/MeshShapes.cpp
        src/Foliage.cpp
        src/ReflectionProbe.cpp
        src/RenderingAssets.cpp
        src/VfxEffect.cpp
        src/Material.cpp
        src/Texture.cpp
        src/TextureStreaming.cpp
        src/ShaderTrace.cpp
        src/RenderComponents.cpp
        src/SkinnedPose.cpp
        src/DeformedMesh.cpp
        src/PlacedDecals.cpp
        src/BlendShapes.cpp
        src/RenderingSettings.cpp
        src/QualityOptions.cpp
        src/Environment.cpp
        src/LensFlare.cpp
        src/RenderingExports.cpp
        src/RenderingPackage.cpp
    RUNTIME_FACTORY createRenderingPackage
    EDITOR_TARGET me_rendering_editor
    EDITOR_SOURCES editor/RenderingEditor.cpp editor/LensFlareEditor.cpp
    EDITOR_FACTORY createRenderingEditor)

# Simplified copies of meshes (me/assets/MeshLods.h): the importers make them, and games for the meshes they make in code.
target_link_libraries(me_rendering PRIVATE me_meshoptimizer)

target_include_directories(me_rendering SYSTEM PRIVATE ${bcdec_SOURCE_DIR})

# Texture compression (editor/TextureCompression.h), for the texture importer and what the editor bakes: a static library
# without UI, so the tests use it too.
if(TARGET me_texture_encoders)
    add_library(me_texture_compression STATIC editor/TextureCompression.cpp editor/Bc6h.cpp editor/LightProfile.cpp)
    target_include_directories(me_texture_compression PUBLIC editor)
    target_link_libraries(me_texture_compression PUBLIC me_rendering PRIVATE me_texture_encoders)
    set_target_properties(me_texture_compression PROPERTIES POSITION_INDEPENDENT_CODE ON)
    me_warnings(me_texture_compression)
    if(ME_BUILD_TESTS)
        add_executable(texture_tests tests/TextureTests.cpp)
        target_link_libraries(texture_tests PRIVATE me_texture_compression)
        me_warnings(texture_tests)
        add_test(NAME texture_tests COMMAND texture_tests)
    endif()
endif()

if(ME_BUILD_TESTS)
    add_executable(mesh_lod_tests tests/MeshLodTests.cpp)
    target_link_libraries(mesh_lod_tests PRIVATE me_rendering)
    me_warnings(mesh_lod_tests)
    add_test(NAME mesh_lod_tests COMMAND mesh_lod_tests)
    add_executable(placed_decal_tests tests/PlacedDecalTests.cpp)
    target_link_libraries(placed_decal_tests PRIVATE me_core me_rendering)
    me_warnings(placed_decal_tests)
    add_test(NAME placed_decal_tests COMMAND placed_decal_tests)
    add_executable(blend_shape_tests tests/BlendShapeTests.cpp)
    target_link_libraries(blend_shape_tests PRIVATE me_core me_rendering)
    me_warnings(blend_shape_tests)
    add_test(NAME blend_shape_tests COMMAND blend_shape_tests)
    add_executable(global_illumination_tests tests/GlobalIlluminationTests.cpp)
    target_link_libraries(global_illumination_tests PRIVATE me_core me_rendering)
    me_warnings(global_illumination_tests)
    if(NOT ME_PLATFORM_WEB)  # (tests in Node.js do not see the sources)
        target_compile_definitions(global_illumination_tests PRIVATE ME_QUALITY_OPTIONS_CS="${CMAKE_CURRENT_SOURCE_DIR}/Managed/QualityOptions.cs")
    endif()
    add_test(NAME global_illumination_tests COMMAND global_illumination_tests)
    if(NOT ME_PLATFORM_WEB)
        add_executable(runtime_mesh_tests tests/RuntimeMeshTests.cpp)
        target_link_libraries(runtime_mesh_tests PRIVATE me_core me_rendering)
        me_warnings(runtime_mesh_tests)
        add_test(NAME runtime_mesh_tests COMMAND runtime_mesh_tests)
    endif()
endif()

# Places in a lightmap for the triangles of models (editor/MeshUnwrap.h), for the importers that write .mesh files: a static
# library without UI, so the tests use it too.
if(TARGET me_xatlas)
    add_library(me_mesh_unwrap STATIC editor/MeshUnwrap.cpp)
    target_include_directories(me_mesh_unwrap PUBLIC editor)
    target_link_libraries(me_mesh_unwrap PUBLIC me_rendering PRIVATE me_xatlas)
    set_target_properties(me_mesh_unwrap PROPERTIES POSITION_INDEPENDENT_CODE ON)
    me_warnings(me_mesh_unwrap)
    if(ME_BUILD_TESTS)
        add_executable(mesh_unwrap_tests tests/MeshUnwrapTests.cpp)
        target_link_libraries(mesh_unwrap_tests PRIVATE me_mesh_unwrap)
        me_warnings(mesh_unwrap_tests)
        add_test(NAME mesh_unwrap_tests COMMAND mesh_unwrap_tests)
    endif()
endif()

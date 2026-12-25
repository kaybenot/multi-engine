# Package me.modeler: graybox modeling in the editor (editor only). The geometry (meshes,
# shapes, operations, files) is a static library without UI, so the tests use it too.
add_library(me_modeler_geometry STATIC editor/PolyMesh.cpp editor/PolyShapes.cpp editor/PolyOps.cpp)
target_include_directories(me_modeler_geometry PUBLIC editor)
target_link_libraries(me_modeler_geometry PUBLIC me_rendering)
set_target_properties(me_modeler_geometry PROPERTIES POSITION_INDEPENDENT_CODE ON)
me_warnings(me_modeler_geometry)

me_add_package(
    EDITOR_TARGET me_modeler_editor
    EDITOR_SOURCES
        editor/ModelerIcons.cpp
        editor/ModelerEditor.cpp
        editor/ModelerScene.cpp
        editor/ModelerPanels.cpp
        editor/ModelerTools.cpp
    EDITOR_LINK me_modeler_geometry me_mesh_unwrap
    EDITOR_FACTORY createModelerEditor)

if(ME_BUILD_TESTS)
    add_executable(modeler_tests tests/ModelerTests.cpp)
    target_link_libraries(modeler_tests PRIVATE me_modeler_geometry)
    me_warnings(modeler_tests)
    add_test(NAME modeler_tests COMMAND modeler_tests)
endif()

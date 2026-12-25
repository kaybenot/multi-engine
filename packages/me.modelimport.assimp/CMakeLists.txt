# Package me.modelimport.assimp: model import through assimp (editor only).
if(NOT TARGET assimp)
    return()
endif()
me_add_package(
    EDITOR_TARGET me_modelimport_editor
    EDITOR_SOURCES editor/ModelImporter.cpp editor/ModelMaterials.cpp editor/ModelImportModule.cpp
    EDITOR_LINK assimp me_mesh_unwrap
    EDITOR_FACTORY createModelImportEditor)

if(ME_BUILD_TESTS AND TARGET me_editor)
    # models written by the test, imported into a project of its own
    add_executable(model_import_tests tests/ModelImportTests.cpp editor/ModelImporter.cpp editor/ModelMaterials.cpp)
    target_include_directories(model_import_tests PRIVATE editor)
    target_link_libraries(model_import_tests PRIVATE me_editor me_animation me_physics me_rendering me_mesh_unwrap assimp)
    me_warnings(model_import_tests)
    add_test(NAME model_import_tests COMMAND model_import_tests)
endif()

# Package me.modelimport.assimp: model import through assimp (editor only).
if(NOT TARGET assimp)
    return()
endif()
me_add_package(
    EDITOR_TARGET me_modelimport_editor
    EDITOR_SOURCES editor/ModelImporter.cpp editor/ModelImportModule.cpp
    EDITOR_LINK assimp me_mesh_lods
    EDITOR_FACTORY createModelImportEditor)

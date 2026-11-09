# Model import (assimp) - editor only.
set(editor_part "")
if(TARGET me_editor_api)
    add_library(me_modelimport_editor STATIC editor/ModelImporter.cpp editor/ModelImportModule.cpp)
    target_link_libraries(me_modelimport_editor PRIVATE me_editor_api assimp)
    me_warnings(me_modelimport_editor)
    set(editor_part EDITOR_TARGET me_modelimport_editor EDITOR_FACTORY createModelImportEditorModule)
endif()
me_register_module(${editor_part})

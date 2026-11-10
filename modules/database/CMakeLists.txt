# Database: the work is done in C# (Engine.Managed: records, queries, background writes; drivers
# in bin/managed/Database, built from managed/Engine.DatabaseDrivers). The module itself only
# switches it on per project, and its editor part adds Project Settings > Database and
# Window > Database (a browser for the tables, rows and SQL).
set(editor_part "")
if(TARGET me_editor_api)
    add_library(me_database_editor STATIC editor/DatabaseEditor.cpp)
    target_link_libraries(me_database_editor PRIVATE me_editor_api)
    me_warnings(me_database_editor)
    set(editor_part EDITOR_TARGET me_database_editor EDITOR_FACTORY createDatabaseEditorModule)
endif()
me_register_module(${editor_part})

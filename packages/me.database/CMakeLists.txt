# Package me.database: Project Settings > Database and the Database window. The database
# itself is C# (managed/Engine.Managed/Database, drivers in Engine.DatabaseDrivers).
me_add_package(
    EDITOR_TARGET me_database_editor
    EDITOR_SOURCES editor/DatabaseEditor.cpp
    EDITOR_FACTORY createDatabaseEditor)

# Package me.projectiles: projectiles on known paths (docs/design/realtime-interactions.md): deterministic ballistic
# paths in segments, hits of the static world on every machine and of entities on the server (me.interactions),
# predicted shots; C# exports.
me_add_package(
    TARGET me_projectiles
    SOURCES
        src/Projectiles.cpp
        src/ProjectilesExports.cpp
        src/ProjectilesPackage.cpp
    RUNTIME_FACTORY createProjectilesPackage
    EDITOR_TARGET me_projectiles_editor
    EDITOR_SOURCES editor/ProjectilesEditor.cpp
    EDITOR_FACTORY createProjectilesEditor)

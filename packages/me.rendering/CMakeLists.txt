# Package me.rendering: rendering data shared by every process (components, mesh and material
# formats, rendering settings). No graphics code: the dedicated server links it too.
me_add_package(
    TARGET me_rendering
    SOURCES
        src/Mesh.cpp
        src/Foliage.cpp
        src/RenderingAssets.cpp
        src/VfxEffect.cpp
        src/Material.cpp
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

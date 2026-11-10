# Package me.rendering: rendering data shared by every process (components, mesh and material
# formats, rendering settings). No graphics code: the dedicated server links it too.
me_add_package(
    TARGET me_rendering
    SOURCES
        src/Mesh.cpp
        src/Material.cpp
        src/RenderComponents.cpp
        src/SkinnedPose.cpp
        src/RenderingSettings.cpp
        src/RenderingPackage.cpp
    RUNTIME_FACTORY createRenderingPackage)

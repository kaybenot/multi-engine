# Package me.lightmaps: light baked into textures over the still parts of a map (docs/design/lightmaps.md). The component and
# the file format everywhere; builds with graphics also draw with them (render/).
me_add_package(
    TARGET me_lightmaps
    SOURCES src/LightmapComponents.cpp src/LightmapFile.cpp src/LightmapsPackage.cpp
    RUNTIME_FACTORY createLightmapsPackage)
me_add_package_rendering(
    TARGET me_lightmaps
    DEFINE ME_LIGHTMAPS_RENDERING
    SOURCES render/LightmapRendering.cpp)

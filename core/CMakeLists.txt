# The core (me_core, shared library): worlds and components (ECS), events, math, logging,
# profiling hooks, assets and scenes, projects and settings, and the package system that
# finds, loads and switches packages. Everything else is a package (packages/).
add_library(me_core ${ME_LIBRARY_TYPE}
    src/core/Log.cpp
    src/core/Curve.cpp
    src/core/InputControls.cpp
    src/core/Profiler.cpp
    src/core/Performance.cpp
    src/core/FrameReport.cpp
    src/core/JobSystem.cpp
    src/core/SerialJobs.cpp
    src/core/ContentPackage.cpp
    src/core/VirtualFiles.cpp
    src/core/Sha256.cpp
    src/core/UserFolders.cpp
    src/world/ComponentRegistry.cpp
    src/world/World.cpp
    src/world/EventBus.cpp
    src/world/Builtins.cpp
    src/world/Spline.cpp
    src/world/WalkableGround.cpp
    src/runtime/Project.cpp
    src/runtime/ProjectSettings.cpp
    src/runtime/StaticColliders.cpp
    src/runtime/LiveHeightFields.cpp
    src/runtime/WorldHost.cpp
    src/packages/Package.cpp
    src/packages/PackageRegistry.cpp
    src/packages/PackageSigning.cpp
    src/packages/VendorFiles.cpp
    src/assets/AssetDatabase.cpp
    src/assets/AssetManager.cpp
    src/assets/GeneratedAssets.cpp
    src/assets/RuntimeMeshes.cpp
    src/assets/AssetAliases.cpp
    src/assets/Scene.cpp
    src/assets/PrefabInstances.cpp
)
add_library(MultiEngine::core ALIAS me_core)
set_target_properties(me_core PROPERTIES OUTPUT_NAME me.core)
me_shared_library(me_core)
target_include_directories(me_core PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(me_core PUBLIC nlohmann_json::nlohmann_json PRIVATE me_zstd me_monocypher ${CMAKE_DL_LIBS})
me_warnings(me_core)

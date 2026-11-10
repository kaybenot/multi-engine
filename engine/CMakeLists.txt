# The engine core: ECS, assets, scenes, replication (server / client hosts), project and
# settings, the module system and the APIs modules implement (physics, profiling).
# Everything optional or platform-specific lives in modules/.
add_library(me_engine STATIC
    src/core/Log.cpp
    src/core/Profiler.cpp
    src/net/BitStream.cpp
    src/net/LoopbackTransport.cpp
    src/world/ComponentRegistry.cpp
    src/world/World.cpp
    src/world/EventBus.cpp
    src/world/Builtins.cpp
    src/replication/Protocol.cpp
    src/replication/RpcRegistry.cpp
    src/replication/ServerHost.cpp
    src/replication/ClientHost.cpp
    src/replication/ClientPrediction.cpp
    src/runtime/PlaySession.cpp
    src/runtime/Project.cpp
    src/runtime/ProjectSettings.cpp
    src/modules/Module.cpp
    src/assets/AssetDatabase.cpp
    src/assets/Mesh.cpp
    src/assets/Material.cpp
    src/assets/Scene.cpp
)
target_include_directories(me_engine PUBLIC include)
target_link_libraries(me_engine PUBLIC nlohmann_json::nlohmann_json)
me_warnings(me_engine)

add_library(me_engine STATIC
    src/core/Log.cpp
    src/net/BitStream.cpp
    src/net/LoopbackTransport.cpp
    src/net/EnetTransport.cpp
    src/world/ComponentRegistry.cpp
    src/world/World.cpp
    src/world/Builtins.cpp
    src/replication/Protocol.cpp
    src/replication/RpcRegistry.cpp
    src/replication/ServerHost.cpp
    src/replication/ClientHost.cpp
    src/runtime/PlaySession.cpp
    src/physics/PhysicsWorld.cpp
    src/replication/ClientPrediction.cpp
    src/assets/AssetDatabase.cpp
    src/assets/Mesh.cpp
    src/assets/Scene.cpp
    src/runtime/Project.cpp
)

if(ME_WITH_DOTNET)
    target_sources(me_engine PRIVATE
        src/scripting/DotNetHost.cpp
        src/scripting/ManagedModule.cpp
        src/runtime/GameRuntime.cpp
    )
    target_compile_definitions(me_engine PUBLIC ME_WITH_DOTNET=1)
    target_link_libraries(me_engine PUBLIC ${CMAKE_DL_LIBS})
endif()

target_include_directories(me_engine PUBLIC include)
target_link_libraries(me_engine PUBLIC nlohmann_json::nlohmann_json PRIVATE me_enet Jolt)
me_warnings(me_engine)

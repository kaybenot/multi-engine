# Package me.netcode: replication (server / client hosts), RPCs, prediction, the in-memory
# network and the play session.
me_add_package(
    TARGET me_netcode
    SOURCES
        src/BitStream.cpp
        src/LoopbackTransport.cpp
        src/JoinedTransport.cpp
        src/TransportProvider.cpp
        src/Protocol.cpp
        src/AdaptiveBudget.cpp
        src/CrowdSheets.cpp
        src/SpawnPacer.cpp
        src/CrowdReplication.cpp
        src/RpcRegistry.cpp
        src/Maps.cpp
        src/MapScenes.cpp
        src/Preload.cpp
        src/MapCells.cpp
        src/CellStreamer.cpp
        src/MapInstance.cpp
        src/ServerHost.cpp
        src/WorkerPool.cpp
        src/SimulationCells.cpp
        src/ClientHost.cpp
        src/ClientAutomation.cpp
        src/ClientPrediction.cpp
        src/LocalServer.cpp
        src/LocalPlayers.cpp
        src/LoadingScreen.cpp
        src/GameSession.cpp
        src/SaveGames.cpp
        src/PlaySession.cpp
        src/NetworkSettings.cpp
        src/NetComponents.cpp
        src/NetcodePackage.cpp
        src/HttpServer.cpp
        src/ServerAdmin.cpp
        src/RemoteProfiler.cpp
        src/RealtimeExports.cpp
        src/PredictedState.cpp
        src/PredictionSteps.cpp
        src/NetGroups.cpp
        src/GroupViews.cpp
        src/StateHistory.cpp
        src/RealtimeGroups.cpp
        src/LagCompensation.cpp
        src/Telemetry.cpp
        src/GroupsExports.cpp
        src/SecureChannel.cpp
    # HTTP (admin channel, the editor's MCP server); Monocypher: encrypted connections (me/net/SecureChannel.h), the hash of a guest's id (LocalServer)
    PRIVATE_LINK $<$<PLATFORM_ID:Windows>:ws2_32> me_monocypher
    RUNTIME_FACTORY createNetcodePackage)

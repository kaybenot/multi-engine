# The game executables. The editor copies them (and the libraries of the game's packages) into
# game builds.

if(NOT ME_PLATFORM_WEB)
    add_subdirectory(rendezvous)  # MultiEngineRendezvous: the rendezvous and relay service for host co-op (no game code)
endif()

if(NOT ME_WITH_DOTNET)
    return()  # games are written in C#: no runtime without the scripting package
endif()

# Loading a built game: game.json, packages, C# (shared by the server and the client)
add_library(me_game_runtime STATIC common/src/GameRuntime.cpp common/src/CrashReport.cpp common/src/GameContent.cpp)
target_include_directories(me_game_runtime PUBLIC common/include)
target_link_libraries(me_game_runtime PUBLIC me_core me_netcode me_scripting)
if(WIN32)
    target_link_libraries(me_game_runtime PUBLIC dbghelp)  # crash reports (minidumps)
endif()
me_warnings(me_game_runtime)

if(NOT ME_PLATFORM_WEB)  # (a browser runs no game server)
    add_subdirectory(server)  # GameServer: dedicated server (headless)
endif()
if(ME_BUILD_GRAPHICS)
    add_subdirectory(client)  # GameClient: the game window
endif()

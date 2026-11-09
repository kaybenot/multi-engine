# The game executables. The editor copies them into game builds.
if(NOT ME_WITH_DOTNET)
    return()  # games are written in C#: no runtime without the scripting module
endif()

# Loading a game build: game.json, content, C# assemblies, modules (shared by server + client).
add_library(me_game_runtime STATIC common/src/GameRuntime.cpp)
target_include_directories(me_game_runtime PUBLIC common/include)
target_link_libraries(me_game_runtime PUBLIC me_engine me_scripting)
me_warnings(me_game_runtime)

add_subdirectory(server)    # GameServer: dedicated server (headless)
if(ME_BUILD_GRAPHICS)
    add_subdirectory(client)  # GameClient: the game window
endif()

# GameServer: the dedicated server. The editor copies it into game builds as <Game>Server.exe.
add_executable(GameServer main.cpp)
target_link_libraries(GameServer PRIVATE me_game_runtime me_net_enet)
me_link_modules(GameServer server)
me_warnings(GameServer)

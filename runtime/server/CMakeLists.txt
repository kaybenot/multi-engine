# GameServer: the dedicated server. The editor copies it into game builds as <Game>Server.exe.
add_executable(GameServer main.cpp)
target_link_libraries(GameServer PRIVATE me_engine)
me_warnings(GameServer)

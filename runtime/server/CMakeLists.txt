add_executable(GameServer main.cpp)
target_link_libraries(GameServer PRIVATE me_game_runtime me_net_enet me_net_websocket)
add_dependencies(GameServer me_packages)  # packages are loaded at run time: build them too
me_warnings(GameServer)
if(MSVC)
    target_sources(GameServer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../common/Game.manifest)
endif()

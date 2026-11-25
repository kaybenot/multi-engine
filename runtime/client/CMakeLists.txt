add_executable(GameClient WIN32 main.cpp Automation.cpp)
target_link_libraries(GameClient PRIVATE me_game_runtime me_net_enet me_graphics me_render)
add_dependencies(GameClient me_packages)  # packages are loaded at run time: build them too
me_warnings(GameClient)
if(MSVC)
    target_link_options(GameClient PRIVATE /ENTRY:mainCRTStartup)
endif()

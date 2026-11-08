# GameClient: the game window. The editor copies it into game builds as <Game>.exe.
add_executable(GameClient WIN32 main.cpp)
target_link_libraries(GameClient PRIVATE me_engine me_render)
me_warnings(GameClient)
if(MSVC)
    # WIN32 subsystem (no console window) with a normal main()
    target_link_options(GameClient PRIVATE /ENTRY:mainCRTStartup)
endif()

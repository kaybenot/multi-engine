if(ME_PLATFORM_WEB)
    # A web game: the client and every package of the web build partially linked into one object, MultiEngineWeb.o,
    # which a game's .NET WebAssembly project links into its module (C# and the engine share one WebAssembly memory:
    # templates/web, docs/design/web-builds.md). C# starts it: me_web_main at the end of main.cpp.
    add_executable(MultiEngineWeb main.cpp Automation.cpp WebMaps.cpp)
    target_link_libraries(MultiEngineWeb PRIVATE me_game_runtime me_graphics me_render me_graphics_webgpu me_net_websocket)
    me_link_packages(MultiEngineWeb)
    target_link_options(MultiEngineWeb PRIVATE -r)
    set_target_properties(MultiEngineWeb PROPERTIES SUFFIX ".o")
    me_warnings(MultiEngineWeb)
    # what the final link (the .NET project's emcc) needs besides the object: the WebGPU port, the browser's WebSocket
    # (me.net.websocket) and the engine's flags
    file(GENERATE OUTPUT ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/MultiEngineWeb.rsp CONTENT
"--use-port=${emdawnwebgpu_SOURCE_DIR}/emdawnwebgpu.port.py
-lwebsocket.js
-sGROWABLE_ARRAYBUFFERS=0
-sSUPPORT_LONGJMP=wasm
")
    # Packs a game's client folder as the editor's build does it, in Node.js (tests/web/run-smoke.sh: there is no editor)
    add_executable(me_pack_game PackGame.cpp)
    target_link_libraries(me_pack_game PRIVATE me_game_runtime)
    me_web_node_executable(me_pack_game)
    me_warnings(me_pack_game)
    # the packages in the object: the libraries the packages' C# names in [DllImport] (WebRuntime.targets)
    get_property(_package_ids GLOBAL PROPERTY ME_PACKAGE_IDS)
    list(JOIN _package_ids "\n" _package_ids)
    file(GENERATE OUTPUT ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/MultiEngineWeb.packages CONTENT "${_package_ids}\n")
    return()
endif()

add_executable(GameClient WIN32 main.cpp Automation.cpp)
target_link_libraries(GameClient PRIVATE me_game_runtime me_net_enet me_net_websocket me_graphics me_render)
add_dependencies(GameClient me_packages)  # packages are loaded at run time: build them too
me_warnings(GameClient)
if(MSVC)
    target_sources(GameClient PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../common/Game.manifest)
    target_link_options(GameClient PRIVATE /ENTRY:mainCRTStartup)
endif()

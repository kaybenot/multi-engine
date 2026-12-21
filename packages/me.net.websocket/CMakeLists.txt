# Package me.net.websocket: game connections over WebSocket (docs/design/web-builds.md). The server and a native client
# are plain sockets (RFC 6455, no TLS: wss:// comes from a proxy in front of the server); in a browser the client is
# the browser's WebSocket (Emscripten's websocket.h, the link needs -lwebsocket.js).
me_add_package(
    TARGET me_net_websocket
    SOURCES src/WebSocketProtocol.cpp src/WebSocketServer.cpp src/WebSocketClient.cpp
    PRIVATE_LINK $<$<PLATFORM_ID:Windows>:ws2_32>)
if(ME_PLATFORM_WEB)
    target_link_options(me_net_websocket INTERFACE -lwebsocket.js)
endif()

if(ME_BUILD_TESTS AND NOT ME_PLATFORM_WEB)
    add_executable(websocket_tests tests/WebSocketTests.cpp)
    target_link_libraries(websocket_tests PRIVATE me_net_websocket me_netcode me_core)
    target_include_directories(websocket_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    me_link_packages(websocket_tests)
    me_warnings(websocket_tests)
    add_test(NAME websocket_tests COMMAND websocket_tests)
endif()

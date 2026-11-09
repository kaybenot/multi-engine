# UDP transport (ENet) for the game server and client.
add_library(me_net_enet STATIC src/EnetTransport.cpp)
target_include_directories(me_net_enet PUBLIC include)
target_link_libraries(me_net_enet PUBLIC me_engine PRIVATE me_enet)
me_warnings(me_net_enet)
me_register_module(RUNTIME_TARGET me_net_enet)

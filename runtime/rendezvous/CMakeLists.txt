# MultiEngineRendezvous: the rendezvous and relay service for host co-op over the internet (me/net/Rendezvous.h).
# A game's developer runs it on a server with a public address; it needs no game files.
add_executable(MultiEngineRendezvous main.cpp ConnectionTest.cpp)
target_link_libraries(MultiEngineRendezvous PRIVATE me_core me_net_enet)
me_warnings(MultiEngineRendezvous)

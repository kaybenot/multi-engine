# Package me.net.enet: the UDP transport of game builds.
me_add_package(
    TARGET me_net_enet
    SOURCES src/EnetTransport.cpp src/SecureChannel.cpp src/PortMapping.cpp src/Rendezvous.cpp
    PRIVATE_LINK me_enet me_monocypher $<$<PLATFORM_ID:Windows>:ws2_32 iphlpapi>)

# Package me.steam (docs/design/steam-and-discord.md): the Steam client's library, loaded at run time from the developer's
# copy of the Steamworks SDK. Nothing of the SDK is needed to build this: src/SteamFlat.h declares the few functions used.
me_add_package(
    TARGET me_steam
    SOURCES src/SteamApi.cpp src/SteamTransport.cpp src/SteamExports.cpp src/SteamPackage.cpp
    RUNTIME_FACTORY createSteamPackage)

if(ME_BUILD_TESTS AND NOT ME_PLATFORM_WEB)
    # a stand-in of Steam's library, under the name the real one has, in a folder of its own
    add_library(fake_steam_api SHARED tests/FakeSteam.cpp)
    if(WIN32)
        set_target_properties(fake_steam_api PROPERTIES OUTPUT_NAME steam_api64 PREFIX "")
    else()
        set_target_properties(fake_steam_api PROPERTIES OUTPUT_NAME steam_api PREFIX lib)
    endif()
    foreach(kind RUNTIME LIBRARY ARCHIVE)
        set_target_properties(fake_steam_api PROPERTIES ${kind}_OUTPUT_DIRECTORY $<1:${CMAKE_CURRENT_BINARY_DIR}/fake>)
    endforeach()
    me_warnings(fake_steam_api)

    add_executable(steam_tests tests/SteamTests.cpp)
    target_link_libraries(steam_tests PRIVATE me_steam me_netcode me_core)
    target_include_directories(steam_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_dependencies(steam_tests fake_steam_api)
    me_link_packages(steam_tests)
    me_warnings(steam_tests)
    add_test(NAME steam_tests COMMAND steam_tests $<TARGET_FILE:fake_steam_api>)
endif()

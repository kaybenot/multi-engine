# Package me.audio.steamaudio: Steam Audio as the spatializer of me.audio (me/audio/Spatializer.h).
# Only the game client and the editor have it - the dedicated server plays no sound.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

# --- Steam Audio SDK (prebuilt: headers + phonon library per platform, Apache-2.0) -------------
set(ME_STEAMAUDIO_VERSION 4.8.1)
FetchContent_Declare(steamaudio
    URL https://github.com/ValveSoftware/steam-audio/releases/download/v${ME_STEAMAUDIO_VERSION}/steamaudio_${ME_STEAMAUDIO_VERSION}.zip
    URL_HASH SHA256=4a0aa5ec1176f38f0b0993a37c2259d9e86f27e22d5e24f83ec4c3cb9a1d5449
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(steamaudio)
if(WIN32)
    set(_phonon_dir ${steamaudio_SOURCE_DIR}/lib/windows-x64)
    set(_phonon_runtime ${_phonon_dir}/phonon.dll)
    set(_phonon_link ${_phonon_dir}/phonon.lib)
elseif(APPLE)
    set(_phonon_dir ${steamaudio_SOURCE_DIR}/lib/osx)
    set(_phonon_runtime ${_phonon_dir}/libphonon.dylib)
    set(_phonon_link ${_phonon_runtime})
else()
    set(_phonon_dir ${steamaudio_SOURCE_DIR}/lib/linux-x64)
    set(_phonon_runtime ${_phonon_dir}/libphonon.so)
    set(_phonon_link ${_phonon_runtime})
endif()
add_library(me_phonon SHARED IMPORTED GLOBAL)
set_target_properties(me_phonon PROPERTIES
    IMPORTED_LOCATION ${_phonon_runtime}
    INTERFACE_INCLUDE_DIRECTORIES ${steamaudio_SOURCE_DIR}/include)
if(WIN32)
    set_target_properties(me_phonon PROPERTIES IMPORTED_IMPLIB ${_phonon_link})
endif()
# next to the executables, like every engine library (game builds copy it: package.json "libraries")
file(MAKE_DIRECTORY ${ME_BIN_DIR})
configure_file(${_phonon_runtime} ${ME_BIN_DIR}/ COPYONLY)
install(FILES ${_phonon_runtime} DESTINATION bin)

me_add_package(
    TARGET me_audio_steamaudio
    SOURCES src/SteamAudioSpatializer.cpp
    PRIVATE_LINK me_phonon
    RUNTIME_FACTORY createSteamAudioPackage)

if(ME_BUILD_TESTS)
    add_executable(steamaudio_tests tests/SteamAudioTests.cpp)
    target_link_libraries(steamaudio_tests PRIVATE me_audio_steamaudio me_audio)
    me_warnings(steamaudio_tests)
    add_test(NAME steamaudio_tests COMMAND steamaudio_tests)
    # the audio thread's time per block with many 3D sounds in a room (run it in Release)
    add_executable(steamaudio_bench tests/SteamAudioBench.cpp)
    target_link_libraries(steamaudio_bench PRIVATE me_audio_steamaudio me_audio)
    me_warnings(steamaudio_bench)
endif()

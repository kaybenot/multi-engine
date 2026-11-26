# Package me.audio: the audio components (all processes, so they replicate), the audio engine
# (miniaudio: decoding, mixing, the output device) and the client system that plays audio events
# on entities. 3D spatialization comes from another package through me/audio/Spatializer.h
# (me.audio.steamaudio); without one, sounds are panned and attenuated by the built-in panner.

# --- miniaudio (one C file + stb_vorbis for .ogg), compiled into this package only -------------
FetchContent_Declare(miniaudio
    URL https://github.com/mackron/miniaudio/archive/refs/tags/0.11.26.tar.gz
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(miniaudio)
add_library(me_miniaudio STATIC src/MiniaudioImpl.c)
target_include_directories(me_miniaudio PUBLIC ${miniaudio_SOURCE_DIR} ${miniaudio_SOURCE_DIR}/extras)
# Third-party code: no warnings of ours (MSVC /W4 would flood the log).
if(MSVC)
    target_compile_options(me_miniaudio PRIVATE /w)
else()
    target_compile_options(me_miniaudio PRIVATE -w)
endif()
if(UNIX AND NOT APPLE)
    target_link_libraries(me_miniaudio PUBLIC ${CMAKE_DL_LIBS} pthread m)
endif()

me_add_package(
    TARGET me_audio
    SOURCES
        src/AudioComponents.cpp
        src/AudioEvent.cpp
        src/AudioEngine.cpp
        src/SoundCache.cpp
        src/SoundFile.cpp
        src/BusStrip.cpp
        src/Panner.cpp
        src/AudioSystem.cpp
        src/AudioExports.cpp
        src/AudioPackage.cpp
    PRIVATE_LINK me_miniaudio
    RUNTIME_FACTORY createAudioPackage
    EDITOR_TARGET me_audio_editor
    EDITOR_SOURCES
        editor/AudioEditor.cpp
        editor/AudioUi.cpp
        editor/AudioDesigner.cpp
        editor/AudioMixerWindow.cpp
        editor/AudioProfilerWindow.cpp
        editor/Waveforms.cpp
    EDITOR_FACTORY createAudioEditor)

if(ME_BUILD_TESTS)
    add_executable(audio_tests tests/AudioTests.cpp)
    target_include_directories(audio_tests PRIVATE src)
    target_link_libraries(audio_tests PRIVATE me_audio)
    me_warnings(audio_tests)
    add_test(NAME audio_tests COMMAND audio_tests)
endif()

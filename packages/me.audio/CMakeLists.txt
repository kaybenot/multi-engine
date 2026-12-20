# Package me.audio: the audio components (all processes, so they replicate), the audio engine
# (miniaudio: decoding, mixing, the output device) and the client system that plays audio events
# on entities. 3D spatialization comes from another package through me/audio/Spatializer.h
# (me.audio.steamaudio); without one, sounds are panned and attenuated by the built-in panner.

# --- miniaudio (one C file + stb_vorbis for .ogg), compiled into this package only -------------
FetchContent_Declare(miniaudio
    URL https://github.com/mackron/miniaudio/archive/refs/tags/0.11.26.tar.gz
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(miniaudio)
# --- Signalsmith Stretch (MIT; header-only, with its Signalsmith Linear (MIT)): clips stretched without changing
# their pitch, decoded once into the sound cache -------------------------------------------------------------------
FetchContent_Declare(signalsmith_linear URL https://github.com/Signalsmith-Audio/linear/archive/refs/tags/0.6.4.tar.gz SOURCE_SUBDIR __none__)
FetchContent_Declare(signalsmith_stretch URL https://github.com/Signalsmith-Audio/signalsmith-stretch/archive/refs/tags/1.4.0.tar.gz SOURCE_SUBDIR __none__)
FetchContent_MakeAvailable(signalsmith_linear signalsmith_stretch)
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
        src/EventNode.cpp
        src/EffectChain.cpp
        src/BuiltinEffects.cpp
        src/EffectsLibrary.cpp
        src/Modulation.cpp
        src/ModProgram.cpp
        src/Music.cpp
        src/Stretch.cpp
        src/Midi.cpp
        src/PluginRegistry.cpp
        src/Loudness.cpp
        src/OfflineRender.cpp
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
        editor/EffectsUi.cpp
        editor/ModulationUi.cpp
        editor/NotesUi.cpp
        editor/AudioDesigner.cpp
        editor/AudioMixerWindow.cpp
        editor/AudioProfilerWindow.cpp
        editor/Waveforms.cpp
    EDITOR_FACTORY createAudioEditor)
# the stretcher's headers, as system headers (their warnings are not ours)
target_include_directories(me_audio SYSTEM PRIVATE ${signalsmith_stretch_SOURCE_DIR} ${signalsmith_linear_SOURCE_DIR}/include ${signalsmith_linear_SOURCE_DIR})

if(ME_BUILD_TESTS)
    add_executable(audio_tests tests/AudioTests.cpp)
    target_include_directories(audio_tests PRIVATE src)
    target_link_libraries(audio_tests PRIVATE me_audio)
    # the reference render of events in the 0.4 formats (tests/LegacyRender.inl)
    target_compile_definitions(audio_tests PRIVATE ME_AUDIO_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    me_warnings(audio_tests)
    add_test(NAME audio_tests COMMAND audio_tests)
    # the audio thread's and the control thread's time in the workstation's scenes (run it in Release;
    # docs/design/audio-workstation-benchmark.md)
    add_executable(audio_bench tests/AudioBench.cpp)
    target_link_libraries(audio_bench PRIVATE me_audio)
    me_warnings(audio_bench)
endif()

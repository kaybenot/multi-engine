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
if(ME_PLATFORM_WEB)
    # The page's sound output is src/WebOutput.cpp: miniaudio only decodes and mixes. (Its own Web Audio backend mixes in
    # a ScriptProcessorNode on the page's thread, with a gap at every long frame.) Streamed sounds are read in short
    # pieces, since that happens on the page's thread too.
    target_compile_definitions(me_miniaudio PUBLIC MA_NO_WEBAUDIO MA_RESOURCE_MANAGER_PAGE_SIZE_IN_MILLISECONDS=250)
endif()
if(UNIX AND NOT APPLE)
    target_link_libraries(me_miniaudio PUBLIC ${CMAKE_DL_LIBS} pthread m)
endif()

# --- libogg + libvorbis (BSD-3-Clause): the Vorbis encoder for baked sounds and exports. Editor only: games decode
# Vorbis with miniaudio's stb_vorbis. Compiled from their sources (their own CMake files are not used).
set(ME_AUDIO_BAKE OFF)
if(ME_BUILD_GRAPHICS)
    set(ME_AUDIO_BAKE ON)
    FetchContent_Declare(libogg URL https://github.com/xiph/ogg/archive/refs/tags/v1.3.6.tar.gz SOURCE_SUBDIR __none__)
    FetchContent_Declare(libvorbis URL https://github.com/xiph/vorbis/archive/refs/tags/v1.3.7.tar.gz SOURCE_SUBDIR __none__)
    FetchContent_MakeAvailable(libogg libvorbis)
    set(ogg_config ${CMAKE_CURRENT_BINARY_DIR}/ogg_config)
    file(WRITE ${ogg_config}/ogg/config_types.h
        "#ifndef __CONFIG_TYPES_H__\n#define __CONFIG_TYPES_H__\n#include <stdint.h>\n"
        "typedef int16_t ogg_int16_t;\ntypedef uint16_t ogg_uint16_t;\ntypedef int32_t ogg_int32_t;\n"
        "typedef uint32_t ogg_uint32_t;\ntypedef int64_t ogg_int64_t;\ntypedef uint64_t ogg_uint64_t;\n#endif\n")
    set(vorbis_lib ${libvorbis_SOURCE_DIR}/lib)
    add_library(me_vorbisenc STATIC
        ${libogg_SOURCE_DIR}/src/bitwise.c ${libogg_SOURCE_DIR}/src/framing.c
        ${vorbis_lib}/analysis.c ${vorbis_lib}/bitrate.c ${vorbis_lib}/block.c ${vorbis_lib}/codebook.c
        ${vorbis_lib}/envelope.c ${vorbis_lib}/floor0.c ${vorbis_lib}/floor1.c ${vorbis_lib}/info.c
        ${vorbis_lib}/lookup.c ${vorbis_lib}/lpc.c ${vorbis_lib}/lsp.c ${vorbis_lib}/mapping0.c ${vorbis_lib}/mdct.c
        ${vorbis_lib}/psy.c ${vorbis_lib}/registry.c ${vorbis_lib}/res0.c ${vorbis_lib}/sharedbook.c
        ${vorbis_lib}/smallft.c ${vorbis_lib}/synthesis.c ${vorbis_lib}/vorbisenc.c ${vorbis_lib}/window.c)
    target_include_directories(me_vorbisenc SYSTEM PUBLIC ${libogg_SOURCE_DIR}/include ${ogg_config} ${libvorbis_SOURCE_DIR}/include)
    target_include_directories(me_vorbisenc PRIVATE ${vorbis_lib})
    set_target_properties(me_vorbisenc PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(me_vorbisenc PRIVATE /w)
        target_compile_definitions(me_vorbisenc PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(me_vorbisenc PRIVATE -w)
        target_link_libraries(me_vorbisenc PUBLIC m)
    endif()
endif()

me_add_package(
    TARGET me_audio
    SOURCES
        src/AcousticGround.cpp
        src/AcousticTiles.cpp
        src/AudioComponents.cpp
        src/AudioEvent.cpp
        src/SoundBanks.cpp
        src/AudioEngine.cpp
        src/EventNode.cpp
        src/EffectChain.cpp
        src/ChainGraph.cpp
        src/BuiltinEffects.cpp
        src/EffectsLibrary.cpp
        src/Modulation.cpp
        src/ModProgram.cpp
        src/Music.cpp
        src/Stretch.cpp
        src/Midi.cpp
        src/Bake.cpp
        src/PluginRegistry.cpp
        src/Loudness.cpp
        src/OfflineRender.cpp
        src/SoundCache.cpp
        src/SoundFile.cpp
        src/Formula.cpp
        src/SoundNodes.cpp
        src/SoundGraph.cpp
        src/SoundGraphPresets.cpp
        src/SoundAnalysis.cpp
        src/GraphInstrument.cpp
        src/AudioFiles.cpp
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
        editor/AudioEditorApi.cpp
        editor/AudioUi.cpp
        editor/EffectsUi.cpp
        editor/AudioDesignerWindows.cpp
        editor/ChainGraphUi.cpp
        editor/KeyboardUi.cpp
        editor/LiveKeys.cpp
        editor/SoundGraphEditor.cpp
        editor/ModulationUi.cpp
        editor/NotesUi.cpp
        editor/AudioDesigner.cpp
        editor/AudioMixerWindow.cpp
        editor/AudioProfilerWindow.cpp
        editor/Waveforms.cpp
    EDITOR_FACTORY createAudioEditor)
if(ME_PLATFORM_WEB)
    target_sources(me_audio PRIVATE src/WebOutput.cpp)
endif()
if(ME_AUDIO_BAKE)
    # baking and the encoder: a library of their own, so that the tests use them without the editor
    add_library(me_audio_bake STATIC editor/AudioBake.cpp)
    target_link_libraries(me_audio_bake PUBLIC me_audio PRIVATE me_vorbisenc)
    set_target_properties(me_audio_bake PROPERTIES POSITION_INDEPENDENT_CODE ON)
    me_warnings(me_audio_bake)
    if(TARGET me_audio_editor)
        target_link_libraries(me_audio_editor PRIVATE me_audio_bake)
    endif()
endif()
# the stretcher's headers, as system headers (their warnings are not ours)
target_include_directories(me_audio SYSTEM PRIVATE ${signalsmith_stretch_SOURCE_DIR} ${signalsmith_linear_SOURCE_DIR}/include ${signalsmith_linear_SOURCE_DIR})

if(ME_BUILD_TESTS)
    add_executable(audio_tests tests/AudioTests.cpp)
    target_include_directories(audio_tests PRIVATE src)
    target_link_libraries(audio_tests PRIVATE me_audio)
    if(ME_AUDIO_BAKE)
        target_include_directories(audio_tests PRIVATE editor)
        target_link_libraries(audio_tests PRIVATE me_audio_bake)
        target_compile_definitions(audio_tests PRIVATE ME_AUDIO_BAKE=1)
    endif()
    # the reference render of events in the 0.4 formats (tests/LegacyRender.inl)
    target_compile_definitions(audio_tests PRIVATE ME_AUDIO_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    me_warnings(audio_tests)
    if(ME_PLATFORM_WEB)
        me_web_node_executable(audio_tests)  # in Node.js, without a device (its add_test: tests/CMakeLists.txt)
    else()
        add_test(NAME audio_tests COMMAND audio_tests)
        set_tests_properties(audio_tests PROPERTIES RUN_SERIAL ON)  # it measures when sounds start
    endif()
    if(NOT ME_PLATFORM_WEB)
        # acoustic probes along navigation meshes baked by me.navigation
        add_executable(probe_placement_tests tests/ProbePlacementTests.cpp)
        target_link_libraries(probe_placement_tests PRIVATE me_audio me_navigation)
        me_warnings(probe_placement_tests)
        add_test(NAME probe_placement_tests COMMAND probe_placement_tests)
    endif()
    # the audio thread's and the control thread's time in the workstation's scenes (run it in Release;
    # docs/design/audio-workstation-benchmark.md)
    add_executable(audio_bench tests/AudioBench.cpp)
    target_link_libraries(audio_bench PRIVATE me_audio)
    me_warnings(audio_bench)
endif()

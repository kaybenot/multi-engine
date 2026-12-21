# Package me.audio.music: instruments (synthesizer, sampler) for instrument tracks of me.audio, and their editors
# (sampler zones, SFZ and SoundFont import). Only the game client and the editor have it - the server plays nothing.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

# TinySoundFont (MIT, pinned to a commit: it has no releases): reads SoundFont 2 files when they are imported into sampler zones (editor only)
FetchContent_Declare(tinysoundfont URL https://github.com/schellingb/TinySoundFont/archive/a3621a19c6504885cd9583e6e26c35bc954fc8ec.tar.gz SOURCE_SUBDIR __none__)
FetchContent_MakeAvailable(tinysoundfont)

me_add_package(
    TARGET me_audio_music
    SOURCES
        src/MusicPackage.cpp
        src/Synth.cpp
        src/Sampler.cpp
    RUNTIME_FACTORY createMusicPackage
    EDITOR_TARGET me_audio_music_editor
    EDITOR_SOURCES
        editor/MusicEditor.cpp
        editor/InstrumentImport.cpp
    EDITOR_FACTORY createMusicEditor)
if(TARGET me_audio_music_editor)  # (not in the web build)
    target_include_directories(me_audio_music_editor SYSTEM PRIVATE ${tinysoundfont_SOURCE_DIR})
    # the panel registry and controls of me.audio's editor (its editor library is linked: a dependency's)
    target_include_directories(me_audio_music_editor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../me.audio/editor)
endif()

if(ME_BUILD_TESTS)
    add_executable(music_tests tests/MusicTests.cpp editor/InstrumentImport.cpp)
    target_include_directories(music_tests SYSTEM PRIVATE ${tinysoundfont_SOURCE_DIR})
    target_include_directories(music_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../me.audio/tests)
    target_link_libraries(music_tests PRIVATE me_audio_music me_audio)
    me_warnings(music_tests)
    add_test(NAME music_tests COMMAND music_tests)
    # the audio thread's time for a whole song made with the instruments (run it in Release)
    add_executable(music_bench tests/MusicBench.cpp)
    target_link_libraries(music_bench PRIVATE me_audio_music me_audio)
    if(TARGET me_audio_bake)  # baked songs and the Vorbis codec's numbers
        target_link_libraries(music_bench PRIVATE me_audio_bake)
        target_include_directories(music_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../me.audio/editor)
        target_compile_definitions(music_bench PRIVATE ME_AUDIO_BAKE=1)
    endif()
    me_warnings(music_bench)
endif()

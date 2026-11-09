# Profiler module: records profiling scopes (me/core/Profiler.h) into captures; the editor part
# shows them (Profiler window) and inspects rendering (Frame Debugger).
add_library(me_profiler STATIC src/Capture.cpp src/Recorder.cpp src/ProfilerModule.cpp)
target_include_directories(me_profiler PUBLIC include)
target_link_libraries(me_profiler PUBLIC me_engine nlohmann_json::nlohmann_json)
me_warnings(me_profiler)

set(editor_part "")
if(TARGET me_editor_api)
    add_library(me_profiler_editor STATIC editor/ProfilerWindow.cpp editor/FrameDebugger.cpp editor/ProfilerEditor.cpp)
    target_link_libraries(me_profiler_editor PRIVATE me_editor_api me_profiler)
    me_warnings(me_profiler_editor)
    set(editor_part EDITOR_TARGET me_profiler_editor EDITOR_FACTORY createProfilerEditorModule)
endif()

me_register_module(RUNTIME_TARGET me_profiler RUNTIME_FACTORY createProfilerModule ${editor_part})

# Package me.profiler: recording (all processes) + Profiler and Frame Debugger windows.
me_add_package(
    TARGET me_profiler
    SOURCES src/Capture.cpp src/Recorder.cpp src/Sampler.cpp src/ProfilerPackage.cpp
    RUNTIME_FACTORY createProfilerPackage
    EDITOR_TARGET me_profiler_editor
    EDITOR_SOURCES editor/ProfilerWindow.cpp editor/ProfilerViews.cpp editor/FrameDebuggerView.cpp editor/FrameDebuggerTree.cpp editor/FrameDebuggerState.cpp editor/FrameDebuggerExport.cpp editor/FrameDebuggerTools.cpp
                   editor/ProfilerEditor.cpp editor/ProfilerTools.cpp
    EDITOR_FACTORY createProfilerEditor)
if(TARGET me_profiler_editor)
    # the Frame Debugger's texture preview shader (debugview, compiled by me.render.universal)
    target_compile_definitions(me_profiler_editor PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
endif()

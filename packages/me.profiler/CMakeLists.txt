# Package me.profiler: recording (all processes) + Profiler and Frame Debugger windows.
me_add_package(
    TARGET me_profiler
    SOURCES src/Capture.cpp src/Recorder.cpp src/ProfilerPackage.cpp
    RUNTIME_FACTORY createProfilerPackage
    EDITOR_TARGET me_profiler_editor
    EDITOR_SOURCES editor/ProfilerWindow.cpp editor/FrameDebugger.cpp editor/ProfilerEditor.cpp editor/ProfilerTools.cpp
    EDITOR_FACTORY createProfilerEditor)

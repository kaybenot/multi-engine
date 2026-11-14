#pragma once
// Editor part of the profiler module: the Profiler window (recordings of the editor, play
// mode, or captures from game builds) and the Frame Debugger (draw calls of the scene view).
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "me/editor/EditorPackage.h"
#include "me/profiler/Capture.h"

namespace me::editor {

class ProfilerEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override;
    void detach() override;
    void update(float dt) override;
    void windows(std::vector<WindowEntry>& out) const override;
    void drawWindows() override;
    void registerTools(ToolRegistry& tools) override;  // profiler_record (ProfilerTools.cpp)

private:
    // Profiler window (ProfilerWindow.cpp)
    void drawProfiler(bool& open);
    void drawToolbar();
    void drawFrameGraph();
    void drawTimeline(const profiler::Frame& frame);
    void drawHierarchy(size_t firstFrame, size_t count);
    void drawCounters(const profiler::Frame& frame);
    void startRecording();
    void stopRecording();
    void openFileDialog(bool save, bool chromeTrace);
    void handleDialogResults();
    // Frame debugger (FrameDebugger.cpp)
    void drawFrameDebugger(bool& open);

    profiler::Capture capture_;  // what the window shows (live snapshot or a loaded file)
    bool live_ = true;            // capture_ follows the recorder
    std::string loadedFile_;
    float refreshTimer_ = 0;
    int selected_ = -1;            // frame index in capture_
    bool followLatest_ = true;
    int rangeFrames_ = 1;          // hierarchy over the selected frame and the ones before it
    int graphCounter_ = -1;        // -1 = frame time, else name index in capture_
    float timelineZoom_ = 1.0f;    // 1 = whole frame
    float timelineOffset_ = 0.0f;  // 0..1 of the frame
    int maxFrames_ = 600;
    bool hierarchyBySelf_ = false;

    std::mutex dialogMutex_;
    struct DialogResult {
        int kind;  // 0 open, 1 save, 2 chrome trace
        std::string path;
    };
    std::vector<DialogResult> dialogResults_;
    int pendingDialogKind_ = 0;

    // profiler_record tool: a recording that answers when its time is up
    struct ToolRecording {
        ToolReply reply;
        float secondsLeft = 0;
        bool startedByTool = false;  // stop it again afterwards
        int top = 25;
    };
    std::vector<ToolRecording> toolRecordings_;
    void updateToolRecordings(float dt);

    // frame debugger
    bool frameDebugging_ = false;
    int drawLimit_ = -1;
    int selectedCall_ = -1;
};

}  // namespace me::editor

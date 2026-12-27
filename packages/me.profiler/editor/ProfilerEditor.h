#pragma once
// Editor part of the profiler module: the Profiler window (recordings of the editor, play
// mode, or captures from game builds) and the Frame Debugger (draw calls of the scene view).
#include <filesystem>
#include <map>
#include <set>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

#include "FrameDebuggerView.h"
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
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) override;  // Frame Debugger previews
    void drawSceneToolbar() override;  // "Capture frame" (the Frame Debugger)
    void drawPreferences() override;   // Profiler: the capture memory limit, frames kept

private:
    // Profiler window (ProfilerWindow.cpp)
    void drawProfiler(bool& open);
    void drawToolbar();
    void drawFrameGraph();
    void drawTimeline(const profiler::Frame& frame);
    void drawSelectionDetails(const profiler::Frame& frame);
    void drawFunctions(size_t firstFrame, size_t count);
    void drawCallTree(size_t firstFrame, size_t count);
    void drawHierarchy(size_t firstFrame, size_t count);
    void drawInverted(size_t firstFrame, size_t count);
    void drawZoneDetails(size_t firstFrame, size_t count);
    void drawCompare();
    void drawCounters(const profiler::Frame& frame);
    // Modules and Memory views (ProfilerViews.cpp)
    void drawModules();
    void drawSamples(size_t firstFrame, size_t count);
    int selectedFunction_ = -1;
    void drawMemory();
    void takeMemorySnapshot();
    // Remote: a game client or dedicated server started with --remote-profiler (ProfilerViews.cpp)
    void drawRemote();
    void updateRemote();
    char remoteHost_[64] = "127.0.0.1";
    int remotePort_ = 7790;
    char remoteToken_[96] = {};
    float remoteSeconds_ = 5.0f;
    std::thread remoteThread_;
    std::mutex remoteMutex_;
    std::string remoteText_;       // the last answer (status, statistics, an error)
    std::string remoteCapture_;    // a finished recording (.meprof JSON), loaded on the main thread
    bool remoteBusy_ = false;
    std::set<std::string> hiddenModules_;
    struct MemorySnapshot {
        std::string time;
        std::vector<rhi::Device::HeapInfo> heaps;
        struct Item {
            std::string name, kind, creator, detail;
            uint64_t bytes = 0;
        };
        std::vector<Item> items;                   // largest first
        std::map<std::string, uint64_t> kinds;     // textures, render targets, meshes, buffers, ...
        std::map<std::string, uint64_t> creators;  // by the source file that made them
        uint64_t graphPool = 0, captures = 0;
        double managedHeap = 0, process = 0;
    };
    std::vector<MemorySnapshot> memorySnapshots_;
    int memoryShown_ = -1, memoryBase_ = -1;
    void openSource(uint32_t name);
    bool zoneMatches(uint32_t name) const;
    void startRecording();
    void stopRecording();
    void openFileDialog(bool save, bool chromeTrace);
    void handleDialogResults();
    // Frame Debugger (FrameDebuggerView.cpp): made when the window first opens
    std::unique_ptr<FrameDebuggerView> frameDebugger_;

    profiler::Capture capture_;  // what the window shows (live snapshot or a loaded file)
    bool live_ = true;            // capture_ follows the recorder
    std::string loadedFile_;
    float refreshTimer_ = 0;
    int selected_ = -1;            // frame index in capture_
    bool followLatest_ = true;
    int rangeFrames_ = 1;          // hierarchy over the selected frame and the ones before it
    static constexpr int kFrameParts = -2;
    int graphCounter_ = -1;        // -1 = frame time, kFrameParts = split into work and waits, else name index in capture_
    float timelineZoom_ = 1.0f;    // 1 = whole frame
    float timelineOffset_ = 0.0f;  // 0..1 of the frame
    int maxFrames_ = 600;
    bool hierarchyBySelf_ = false;
    // search (highlighted in the timeline, filters the tables), "only zones longer than"
    char search_[96] = {};
    float thresholdMs_ = 0.0f;
    int selectedZone_ = -1;   // name index: its callers / callees (and the zone selected on the timeline)
    // the timeline's selection: one zone (index into capture_.zones) or one GPU zone; the details under it
    int64_t timelineZone_ = -1, timelineGpu_ = -1;
    std::set<uint16_t> collapsedThreads_;  // timeline lanes shown as one row
    bool zoomToSelection_ = false;
    // the frame graph: a range of frames dragged out for the tables (-1: the last rangeFrames_ frames)
    int rangeFirst_ = -1, rangeLast_ = -1;
    int dragStart_ = -1;
    // Functions: 0 tree, 1 list, 2 inverted; source 0 zones, 1 C++ samples
    int functionsMode_ = 0, functionsSource_ = 0;
    bool expandHottest_ = false;
    std::vector<profiler::CallNode> callTree_;   // cached for the shown range
    size_t callTreeFirst_ = SIZE_MAX, callTreeCount_ = 0, callTreeFrames_ = 0;
    bool confirmDeep_ = false;  // the deep profiling confirmation popup
    int slowestCursor_ = 0;   // "next slowest frame"
    // comparison: two ranges of this capture, or this capture against a file
    profiler::Capture compareFile_;
    std::string compareFileName_;
    bool compareWithFile_ = false;
    int compareA_[2] = {0, 0}, compareB_[2] = {0, 0};  // first frame, count
    std::string cppEditor_ = "code";  // command opening C++ files at a line ("code", "cursor", ...)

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
    // frame_capture tool: answers when the capture is complete
    std::vector<ToolReply> toolCaptures_;
    void openFrameDebugger();
    void makeFrameDebugger();
    // A GPU zone was clicked: the Frame Debugger captures the graph `track` and selects `pass`.
    void openGpuPass(const std::string& track, const std::string& pass);
    std::string pendingGpuTrack_, pendingGpuPass_;
};

}  // namespace me::editor

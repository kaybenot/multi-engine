#pragma once
// The Frame Debugger window (Window > Analysis > Frame Debugger): a captured frame step by step
// (docs/design/profiler-frame-debugger.md). Everything it shows comes from the capture
// (me/render/FrameCapture.h): the render graph, the RHI command lists and the RHI objects' debug
// records. It knows no pass, no feature and no texture by name.
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>
#include <nlohmann/json_fwd.hpp>

#include "me/render/CaptureTree.h"
#include "me/render/FrameCapture.h"
#include "me/render/TexturePreview.h"

namespace me::editor {

class EditorContext;

/// The name of a texture format ("RGBA16Float"), for the Frame Debugger's views.
const char* captureFormatName(rhi::Format f);

class FrameDebuggerView {
public:
    explicit FrameDebuggerView(EditorContext& context);
    ~FrameDebuggerView();
    FrameDebuggerView(const FrameDebuggerView&) = delete;
    FrameDebuggerView& operator=(const FrameDebuggerView&) = delete;

    void update();
    void draw(bool& open);
    /// Records the texture previews of the frame (EditorPackage::renderOffscreen).
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex);
    /// Captures the next frame of the graphs labelled `filter` ("" = every graph).
    void requestCapture(const std::string& filter);
    /// Captures the view chosen in the window (the toolbar, Ctrl+F11, the scene view's toolbar).
    void captureTarget();
    bool capturing() const { return pending_ != nullptr; }
    const std::shared_ptr<render::FrameCapture>& capture() const { return capture_; }
    /// Selects a pass by name in the shown capture (the profiler's GPU track opens it here).
    bool selectPass(const std::string& graph, const std::string& pass);
    void close();  // drops the capture (its GPU memory)
    void setMemoryLimit(uint64_t megabytes) { memoryLimitMb_ = megabytes; }
    /// The capture as JSON for AI assistants (MCP tools: FrameDebuggerTools.cpp).
    nlohmann::json summary(int topPasses) const;
    /// Selects a pass (and a command) like a click in the tree, and describes it.
    nlohmann::json inspect(const std::string& graph, const std::string& pass, int event, int maxEvents);
    /// "Open in the profiler" (a row's menu): the graph's label and the pass's name.
    std::function<void(const std::string& graph, const std::string& pass)> onOpenProfiler;


private:
    // which snapshot of a resource the preview shows
    enum class Moment : uint8_t { AfterEvent, BeforePass, AfterPass, StartOfFrame };
    enum class Compare : uint8_t { None, BeforeAfter, Other, Difference };
    struct Preview {
        render::TexturePreview preview;
        render::TexturePreview::Params params;
        uint64_t uiTexture = 0;           // ImGui texture of the output
        rhi::TextureView uiView;          // the output view uiTexture was made for
        uint32_t resource = UINT32_MAX;   // in the shown graph
        rhi::Texture live;                // a texture outside the graph (materials): shown as it is now
        uint64_t liveSerial = 0;          // its identity: a newer texture with the same handle is not it
        uint32_t snapshot = UINT32_MAX;   // what is shown (resolved each frame)
        bool autoRange = true;
        bool rangeDone = false;           // auto range measured for the current snapshot / mip / layer
        uint32_t rangeFor = UINT32_MAX;
        bool rangePending = false;        // a readback for the range / histogram is in flight
        std::vector<float> histogram;     // 64 bins over [min, max] of the shown channels
        float histogramMin = 0, histogramMax = 1;
        bool pinned = false;              // kept when the selection in the tree changes
    };

    // ---- navigation: every "Show", link and menu goes through these (the right tab, the moment,
    // the selection; a pass is chosen when none is)
    enum class Tab : uint8_t { None, Textures, Pipeline, Buffers, Pass, Resources, PixelHistory };
    void showTexture(uint32_t resource, Moment moment);
    void showLiveTexture(rhi::Texture texture);
    void showBuffer(uint32_t resource, rhi::Buffer buffer, uint64_t offset);
    Tab requestedTab_ = Tab::None;   // switched to on the next draw (ImGuiTabItemFlags_SetSelected)
    float highlightUntil_ = 0;       // the preview / buffer view flashes briefly after a "Show"

    // ---- drawing
    void drawToolbar();
    void drawEmptyState();
    void drawGroupSummary(uint32_t node);
    void drawLastFrame();
    void drawTree();
    void drawTreeRow(uint32_t row);
    void drawNodeMenu(uint32_t node);
    void drawPathBar();
    void drawDetails();
    void drawTextureTab();
    void drawPreviewImage(Preview& p, const char* id, float width, float height);
    void drawViewOptions(const rhi::TextureDesc& desc);
    void drawResourceHistory();
    void previewKeys();
    /// A tooltip for a texture's name: its size, format and a small picture (the hover preview).
    void resourceTooltip(uint32_t resource);
    std::vector<uint32_t> writerPasses(uint32_t resource) const;
    void drawPipelineTab();
    void drawBuffersTab();
    void drawResourcesTab();
    void drawPassTab();
    void drawPixelHistory();

    // ---- helpers
    const render::CaptureGraph* graph() const;
    const render::CapturePass* pass() const;
    std::string eventText(const render::CapturePass& p, uint32_t event) const;
    std::string eventText(const render::CapturePass& p, uint32_t event, const render::CaptureState& state) const;
    /// The GPU state at an event from the nearest checkpoint (every kCheckpoint commands of a pass).
    render::CaptureState stateAt(uint32_t graph, uint32_t pass, uint32_t event) const;

    // ---- the tree (FrameDebuggerTree.cpp): a model built once per capture, rows flattened when the
    // expanded nodes, the search or the filters change, drawn with a clipper (only visible rows)
    void rebuildTree();
    void updateFilter();
    void buildRows();
    std::string nodeLabel(uint32_t node) const;
    void selectNode(uint32_t node, bool userClick);
    void revealNode(uint32_t node);
    uint32_t selectedNode() const;
    void setExpanded(uint32_t node, bool open);
    bool isExpanded(uint32_t node) const;
    void saveViewSettings();
    std::string resourceLabel(uint32_t resource) const;
    uint32_t resolveSnapshot(const Preview& p, bool before) const;
    void choosePreviewResource(Preview& p, uint32_t resource);
    void autoRange(Preview& p, rhi::Texture texture, const rhi::TextureDesc& desc);
    void selectEvent(uint32_t pass, uint32_t event);
    std::vector<uint32_t> tagEntities(const render::CapturePass& p, uint32_t event) const;
    std::string assetName(uint64_t asset) const;
    void exportPng(const Preview& p);
    void exportExr(const Preview& p);
    void showBufferBytes(const std::vector<uint8_t>& bytes, uint64_t offset, const rhi::ReflectedField* layout);
    /// The bytes of a snapshot buffer: read back in the background (null until they arrived).
    const std::vector<uint8_t>* snapshotBytes(uint32_t snapshot);
    void installCapture(std::shared_ptr<render::FrameCapture> capture);
    /// A texture of the shown capture or a live one, by identity: false when it is gone.
    bool textureUsable(rhi::Texture t, uint64_t serial) const;

    // ---- readbacks in the background (no waiting for the GPU while the window draws)
    struct Readback {
        rhi::Buffer buffer;
        uint64_t ticket = 0;
        uint64_t bytes = 0;
        std::function<void(const uint8_t*, uint64_t)> done;  // the bytes (null: failed)
    };
    std::vector<Readback> readbacks_;
    /// Copies (texture mip / layer, or a buffer range) into a readback buffer without waiting.
    bool readTextureAsync(rhi::Texture texture, const rhi::TextureDesc& desc, uint32_t mip, uint32_t layer,
                          std::function<void(const std::vector<float>& rgba, uint32_t width, uint32_t height)> done);
    bool readBufferAsync(rhi::Buffer buffer, uint64_t offset, uint64_t bytes, std::function<void(const uint8_t*, uint64_t)> done);
    void updateReadbacks();

    EditorContext& context_;
    std::shared_ptr<render::FrameCapture> capture_;  // the one shown (complete)
    std::shared_ptr<render::FrameCapture> pending_;  // requested, not complete yet
    std::string pendingFilter_;                       // the graph label it waits for ("" = every graph)
    std::string captureError_;                        // why the last request captured nothing (MCP)
    int target_ = 0;                                  // 0 Scene view, 1 Game view, 2 every graph
    uint64_t memoryLimitMb_ = 1536;
    std::string status_;

    // selection
    int graph_ = 0;
    int pass_ = -1;
    int event_ = -1;
    uint32_t groupNode_ = UINT32_MAX;  // a graph / group / repeat node selected (no pass)
    bool scrollToSelection_ = false;
    // the tree
    render::CaptureTree tree_;
    render::CaptureTreeOptions treeOptions_;
    std::vector<std::string> nodeText_;          // per node: what the row shows (commands described once)
    std::vector<uint8_t> nodeShown_;             // per node: passes the search and the filters (or has such a descendant)
    std::vector<uint8_t> nodeMatch_;             // per node: matches the search itself (highlighted)
    std::vector<uint32_t> rows_;                 // the visible rows, in order
    std::set<std::string> expanded_;             // keys of the expanded nodes (kept between captures)
    bool rowsDirty_ = true, filterDirty_ = true;
    std::chrono::steady_clock::time_point searchEdited_{};
    std::string searchApplied_;
    static constexpr uint32_t kCheckpoint = 64;
    // per graph, per pass: the state every kCheckpoint commands (stateAt from the nearest one)
    std::vector<std::vector<std::vector<render::CaptureState>>> checkpoints_;
    std::string selectedKey_;                    // the selected node's key: kept for the next capture
    // tree filters
    char search_[128] = {};
    bool onlyDraws_ = false, onlyDispatches_ = false, showState_ = false;
    bool selectedEntityOnly_ = false;
    bool selectObjects_ = true;  // selecting a draw selects its entities in the editor
    uint32_t filterResource_ = UINT32_MAX;
    uint32_t filterEntity_ = 0;  // the entity the "selected entity" filter was computed for

    // previews
    Preview main_, other_;
    // a small picture of a texture under the cursor (tooltips of names): asked for while drawing,
    // recorded in the next renderOffscreen
    render::TexturePreview hoverPreview_;
    uint64_t hoverUi_ = 0;
    rhi::TextureView hoverUiView_;
    uint32_t hoverWanted_ = UINT32_MAX, hoverRecorded_ = UINT32_MAX;  // snapshots
    bool viewOptionsOpen_ = true;
    float treeWidth_ = 0;     // the tree's width (kept in the editor's settings), 0 = a third of the window
    bool oneToOne_ = false;  // zoom so that one texel is one pixel (next draw of the preview)
    Moment moment_ = Moment::AfterEvent;
    Compare compare_ = Compare::None;
    float zoom_ = 1.0f;
    ImVec2 center_{0.5f, 0.5f};
    int hoverX_ = -1, hoverY_ = -1;  // texel under the cursor (main preview)
    bool shaderReady_ = false;
    bool shaderFailed_ = false;
    std::string shaderDir_;

    // buffers tab
    uint32_t bufferResource_ = UINT32_MAX;
    rhi::Buffer bufferHandle_;
    uint64_t bufferOffset_ = 0;
    int bufferView_ = 0;  // 0 layout, 1 float, 2 uint, 3 hex
    int bufferRows_ = 64;
    std::map<uint32_t, std::vector<uint8_t>> snapshotCache_;  // read back snapshot buffers

    // replay: the selected command (slot 0) and the one before it (slot 1), in the background, once the
    // selection stayed put for a moment (arrow keys move through the tree without replaying each step)
    bool replayOn_ = true;
    int replayGraph_ = -1, replayPass_ = -1, replayEvent_ = -1;
    bool replayBefore_ = false;
    bool replayBeforePending_ = false;  // slot 1 starts once slot 0 is done
    bool replayAnyway_ = false;         // the user allowed zeros for unknown content (this pass)
    std::chrono::steady_clock::time_point selectionTime_{};
    void updateReplay();
    void startReplay(bool anyway);
    bool replaying() const;  // the shown snapshots come from a replay of the selected command
    bool replayPending() const;
    // pixel history (in the background: PixelHistoryJob)
    std::unique_ptr<render::PixelHistoryJob> historyJob_;
    std::vector<render::PixelHistoryEntry> history_;
    int historyX_ = -1, historyY_ = -1;
    uint32_t historyResource_ = UINT32_MAX;
    // the previous session lost the GPU while this window was replaying (Library/FrameDebugger/device-lost.txt)
    std::string deviceLostNote_;
    std::string deviceLostFile_;
};

}  // namespace me::editor

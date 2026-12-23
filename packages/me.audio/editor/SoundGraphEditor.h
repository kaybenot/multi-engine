#pragma once
// The Sound Graph window: makes a sound from nodes (me/audio/SoundGraph.h). Oscillators, noise, strings and struck
// bodies on the left, through envelopes and filters, into the output on the right; the panel shows the selected node
// or, with nothing selected, the sound's own settings (length, loop, variation, macros). Below: the shape of the sound
// as it is now, what it measures, and a keyboard that plays the graph as an instrument.
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "KeyboardUi.h"
#include "LiveKeys.h"
#include "me/audio/SoundGraph.h"
#include "me/core/SerialJobs.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/NodeCanvas.h"

namespace me::editor {
class EditorContext;

class SoundGraphEditor : private NodeCanvasHost {
public:
    SoundGraphEditor();
    ~SoundGraphEditor() override;
    void drawWindow(EditorContext& context, bool& open, bool focus);
    // Opens a graph (the window is shown by the caller); asks first when the current one has unsaved changes.
    void open(EditorContext& context, const std::filesystem::path& file);
    // The open graph changed on disk (a tool wrote it): read again unless it is being edited here.
    void filesChanged();
    const std::filesystem::path& file() const { return path_; }
    void stopPreview();

private:
    void canvasNodes(std::vector<CanvasNode>& nodes) override;
    void canvasLinks(std::vector<CanvasLink>& links) override;
    void drawNodeWidgets(const CanvasNode& node, const CanvasNodeLayout& layout, float zoom) override;
    void moveNodes(const std::set<CanvasNodeId>& nodes, float dx, float dy) override;
    void bringToFront(CanvasNodeId) override {}
    bool connect(CanvasPin output, CanvasPin input) override;
    CanvasPin detachInput(CanvasPin input) override;
    void deleteLink(const CanvasLink& link) override;
    void disconnectNodes(const std::set<CanvasNodeId>& nodes) override;
    void deleteNodes(const std::set<CanvasNodeId>& nodes) override;
    void copyNodes(const std::set<CanvasNodeId>& nodes) override;
    std::set<CanvasNodeId> paste(float x, float y) override;
    void requestUndo() override { doc_.undo(); }
    void requestRedo() override { doc_.redo(); }
    void requestSave() override {}  // Ctrl+S is the document's (AssetDocument::handleShortcuts)
    void openSearch(float x, float y, CanvasPin pin) override { search_.open(x, y, pin); }

    struct Port {
        std::string input;  // an input's or a parameter's id
        int param = -1;     // of the node's paramInfos(), -1: an input
    };
    struct Item {
        int node = 0;  // in graph_.nodes
        std::vector<audio::ParamInfo> params;
        std::vector<Port> ins;
        std::vector<int> options;  // parameters without a pin
        bool text = false;         // a first option row for its formula, sound, effect or macro
    };
    static CanvasNodeId idOf(const std::string& name);
    void collect();
    void load(const std::filesystem::path& file);
    void draw();
    void drawToolbar();
    void drawPanel();
    void drawNodePanel(audio::SoundNode& node, const Item& item);
    void drawGraphPanel();
    void drawSound(float height);
    void drawSearch();
    bool textWidget(audio::SoundNode& node, const audio::SoundNodeInfo& info, float width, bool large);
    void addNode(const std::string& type, float x, float y, CanvasPin pin);
    void changed(bool sound = true);
    void render();    // hands the graph to the worker
    void takeRender();
    void play();

    EditorContext* context_ = nullptr;
    std::filesystem::path path_;
    bool loaded_ = false;
    std::string error_;
    audio::SoundGraphDesc graph_;
    AssetDocument doc_;
    std::map<CanvasNodeId, Item> items_;
    NodeCanvas canvas_;
    CanvasView view_;
    NodeSearch search_;
    bool framed_ = false;
    bool edited_ = false;       // this frame, by a widget
    // the sound as it is now
    struct Render {
        uint64_t generation = 0;
        std::shared_ptr<audio::SoundData> sound;
        std::vector<audio::SoundGraphIssue> issues;
        audio::SoundAnalysis analysis;
        std::vector<float> peaks;
        std::filesystem::path file;  // where it can be played from
    };
    uint64_t generation_ = 0;
    Render shown_;
    std::mutex mutex_;
    std::vector<Render> finished_;
    bool playWhenReady_ = false;
    bool auto_ = false;  // plays after every change
    audio::InstanceId preview_ = 0;
    // the keyboard
    bool keysOpen_ = false;
    audioui::KeyboardView keyboard_;
    audioui::LiveKeys keys_;
    SerialJobs work_;  // (the last member: destroyed first)
};

}  // namespace me::editor

#pragma once
// The Animator window: edits an animator controller (.animator) as a graph of states with
// transition arrows, its parameters, and the selected state's / transition's settings. Layers are
// tabs: each has a graph of its own over the same parameters, and its settings (blend, weight,
// weight parameter, bone mask). In play mode it shows the state the selected entity is in.
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "me/animation/AnimatorController.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/NodeCanvas.h"

namespace me::editor {

class EditorContext;

// Edits one .animator file. Changes are kept until saved (Ctrl+S; undo / redo, the unsaved
// marker and the question before they are lost come from AssetDocument). The graph is drawn on the
// editor's NodeCanvas: states are nodes without ports, transitions are edges from node to node.
class AnimatorWindow : private NodeCanvasHost {
public:
    AnimatorWindow();
    void open(const std::filesystem::path& file);  // asks first when the current file has unsaved changes
    // The window (title with the unsaved marker); `open` = false asks before closing with unsaved changes.
    void drawWindow(EditorContext& context, bool& open);
    const std::filesystem::path& file() const { return path_; }
    void reloadIfShowing(const std::filesystem::path& file);

private:
    void load(const std::filesystem::path& file);
    void draw(EditorContext& context);
    void drawParameters();
    void drawLayerTabs();
    void drawLayerSettings();
    // The machine the graph shows: the base layer (the controller) or a layer's.
    anim::AnimatorController& m() { return layer_ == 0 ? c_ : c_.layers[static_cast<size_t>(layer_) - 1].machine; }
    const anim::AnimatorController& m() const { return layer_ == 0 ? c_ : c_.layers[static_cast<size_t>(layer_) - 1].machine; }
    void drawGraph(EditorContext& context);
    void drawSelection(EditorContext& context);
    bool drawMotionPicker(EditorContext& context, anim::AnimatorStateDef& state);
    int addState(const std::string& name, float x, float y);
    void removeState(int index);
    void selectLayer(int layer);
    void clearSelection();
    void updateLiveState(EditorContext& context);
    int selectedState() const;       // the one selected state (-1: none or several)
    int selectedTransition() const;  // the one selected transition (-1: none or several)

    // ---- canvas (states: node id = index + 1; Any State: kAnyState; transitions: edge key = index)
    void canvasNodes(std::vector<CanvasNode>& nodes) override;
    void canvasLinks(std::vector<CanvasLink>& links) override { (void)links; }
    void canvasEdges(std::vector<CanvasEdge>& edges) override;
    void drawNodeWidgets(const CanvasNode& node, const CanvasNodeLayout& layout, float zoom) override;
    void moveNodes(const std::set<CanvasNodeId>& nodes, float dx, float dy) override;
    void bringToFront(CanvasNodeId node) override { (void)node; }
    bool connect(CanvasPin output, CanvasPin input) override { return (void)output, (void)input, false; }  // (no ports)
    CanvasPin detachInput(CanvasPin input) override { return (void)input, CanvasPin{}; }
    void deleteLink(const CanvasLink& link) override { (void)link; }
    bool connectNodes(CanvasNodeId from, CanvasNodeId to) override;
    void deleteEdges(const std::set<uint32_t>& edges) override;
    void disconnectNodes(const std::set<CanvasNodeId>& nodes) override;
    void deleteNodes(const std::set<CanvasNodeId>& nodes) override;
    void copyNodes(const std::set<CanvasNodeId>& nodes) override;
    std::set<CanvasNodeId> paste(float x, float y) override;
    void requestUndo() override { doc_.undo(); }
    void requestRedo() override { doc_.redo(); }
    void requestSave() override {}  // Ctrl+S is the document's, in the whole window (AssetDocument::handleShortcuts)
    void openSearch(float x, float y, CanvasPin pin) override;  // right-click / Space on the background: the graph menu
    void nodeMenu(const std::set<CanvasNodeId>& selection) override;

    // What the canvas looks at in a layer (not saved: framed on the states when first shown).
    struct LayerView {
        CanvasView view;
        float anyX = 0, anyY = 0;  // where "Any State" is drawn
        bool framed = false;
    };
    LayerView& layerView();

    std::filesystem::path path_;
    anim::AnimatorController c_;
    bool loaded_ = false;
    std::string error_;
    int layer_ = 0;  // the layer shown (0: base)
    bool layerForced_ = false;
    std::map<int, LayerView> views_;  // by layer
    NodeCanvas canvas_;
    bool menuRequested_ = false;
    float menuX_ = 0, menuY_ = 0;  // where a state made from the graph menu goes (graph units)
    EditorContext* context_ = nullptr;  // while drawing
    int liveState_ = -1, liveNext_ = -1;  // play mode: the selected entity's state (and the one it fades to)
    float liveTime_ = 0.0f;
    AssetDocument doc_;
};

}  // namespace me::editor

#pragma once
// The Shader Graph window: one per open .shadergraph file.
//
//   left:   Blackboard (material properties), Engine Inputs (camera, lights, time, ... to drag
//           onto the canvas) and the Graph Inspector (graph settings, the
//           selected node's settings, the selected property)
//   center: the canvas: nodes and links. Right-click or Space: add a node. Drag from a pin:
//           connect (drop on empty space: add a node already connected). Middle / right drag:
//           pan, wheel: zoom, F: frame. Ctrl+C/V/D, Delete, Ctrl+Z/Y, Ctrl+S.
//   corner: the main preview (the graph compiled in the background as you edit).
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "Compiler.h"
#include "Graph.h"
#include "NodeLibrary.h"
#include "Preview.h"
#include "me/assets/AssetDatabase.h"

namespace me::editor {
class EditorContext;
}

namespace me::shadergraph {

class GraphEditor {
public:
    GraphEditor(editor::EditorContext& context, AssetId asset);
    ~GraphEditor();

    bool load(std::string* error);
    // Draws the window. Returns false once it was closed.
    bool draw();
    void renderOffscreen(VkCommandBuffer cmd, uint32_t frameIndex, float time);
    void focus() { focusRequested_ = true; }
    bool save();
    void onAssetsChanged();  // textures / custom node files changed: recompile the preview

    AssetId asset() const { return asset_; }
    bool dirty() const { return revision_ != savedRevision_; }
    bool focused() const { return focused_; }
    const std::string& title() const { return name_; }

private:
    struct PinRef {
        NodeId node = kNoNode;
        int port = -1;
        bool output = false;
        bool valid() const { return node != kNoNode && port >= 0; }
    };
    struct NodeLayout {
        ImVec2 min, max;  // screen rect
        float header = 0;
        std::vector<ImVec2> inPins, outPins;      // screen positions (by port index)
        std::vector<bool> inVisible;              // master node ports hidden by settings
        std::vector<PortDef> ins, outs;
        std::vector<PortType> inTypes, outTypes;  // resolved for drawing (colors)
        const NodeDef* def = nullptr;
    };

    // --- actions (all go through these, so undo works)
    void changed();  // the graph was modified (undo step + recompile)
    // Only a value changed (an inline input, a property default, a texture): the preview gets
    // the new values at once when the value has a live slot, otherwise this is changed().
    void valueChanged(const std::string& reference);
    void commitUndo();
    void undo();
    void redo();
    NodeId addNode(const std::string& type, ImVec2 graphPos);
    void deleteSelection();
    void duplicateSelection();
    void copySelection();
    void paste(ImVec2 graphPos);
    void frameNodes(bool selectedOnly);

    // --- drawing
    void drawToolbar();
    void drawBlackboard();
    void drawEngineInputs();
    std::string nodeTitle(const Node& node) const;
    void drawInspector();
    void drawGraphSettings();
    void drawNodeSettings(Node& node);
    void drawPropertySettings(Property& property);
    void drawCanvas();
    void layoutNodes();
    void drawNode(Node& node, NodeLayout& layout);
    bool drawInlineValue(Node& node, int input, const PortDef& port, PortType type, ImVec2 at, float width);
    void drawSearchPopup();
    void drawPreviewOverlay(ImVec2 canvasMin, ImVec2 canvasMax);
    void drawCodeWindow();
    void drawClosePrompt();
    bool texturePicker(const char* id, uint64_t& texture);
    bool slangFilePicker(const char* id, std::string& hexId);
    std::vector<PortDef> visibleInputs(const Node& node, std::vector<bool>& visible) const;

    // --- helpers
    ImVec2 toScreen(float x, float y) const;
    ImVec2 toGraph(ImVec2 screen) const;
    PinRef pinAt(ImVec2 screen) const;
    NodeId nodeAt(ImVec2 screen) const;
    int linkAt(ImVec2 screen) const;
    void requestCompile();
    void pollCompile();
    std::string errorOf(NodeId node) const;

    editor::EditorContext& context_;
    AssetId asset_;
    std::filesystem::path path_;
    std::string name_;
    std::string windowId_;
    Graph graph_;
    uint64_t revision_ = 0, savedRevision_ = 0;
    bool open_ = true;
    bool focusRequested_ = true;
    bool focused_ = false;
    bool closePrompt_ = false;

    // undo
    std::vector<nlohmann::json> undo_, redo_;
    nlohmann::json committed_;
    bool pendingCommit_ = false;

    // canvas state
    ImVec2 canvasMin_, canvasMax_;
    std::map<NodeId, NodeLayout> layout_;
    std::set<NodeId> selection_;
    std::string selectedProperty_;
    enum class Drag { None, Nodes, Link, Box, Pan } drag_ = Drag::None;
    PinRef dragPin_;
    ImVec2 dragStart_;
    bool rightDragged_ = false;
    int hoveredLink_ = -1;
    // node search
    bool openSearch_ = false;
    ImVec2 searchGraphPos_;
    PinRef searchPin_;  // connect the new node to this pin
    std::string searchText_;
    int searchIndex_ = 0;
    // inspector
    enum class InspectorTab { Graph, Node, Property } inspectorTab_ = InspectorTab::Graph;
    std::string renameProperty_;
    char renameBuffer_[64] = {};
    bool renameFocus_ = false;

    // compile + preview
    BackgroundCompiler compiler_;
    bool compileRequested_ = false;
    double compileAt_ = 0.0;
    uint64_t compiledRevision_ = 0, requestedRevision_ = 0;
    CompileResult result_;
    bool resultValid_ = false;
    std::map<NodeId, std::string> nodeErrors_;
    std::vector<std::string> graphErrors_;
    Preview preview_;
    bool previewReady_ = false;
    bool previewSelected_ = false;  // preview the selected node instead of the whole graph
    NodeId previewedNode_ = kNoNode;
    bool showCode_ = false;
    float previewSize_ = 220.0f;
};

}  // namespace me::shadergraph

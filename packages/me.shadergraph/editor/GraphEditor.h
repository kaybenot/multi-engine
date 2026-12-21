#pragma once
// The Shader Graph window: one per open .shadergraph file.
//
//   left:   Blackboard (material properties), Engine Inputs (camera, lights, time, ... to drag
//           onto the canvas) and the Graph Inspector (graph settings, the
//           selected node's settings, the selected property)
//   center: the canvas (me/editor/NodeCanvas.h, shared with the other graph windows): nodes and
//           links. Right-click or Space: add a node. Drag from a pin: connect (drop on empty
//           space: add a node already connected). Middle / right drag: pan, wheel: zoom, F: frame.
//           Ctrl+C/V/D, Delete, Ctrl+Z/Y, Ctrl+S.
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
#include "me/editor/NodeCanvas.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/Undo.h"

namespace me::editor {
class EditorContext;
}

namespace me::shadergraph {

class GraphEditor : private editor::NodeCanvasHost {
public:
    GraphEditor(editor::EditorContext& context, AssetId asset);
    ~GraphEditor() override;

    bool load(std::string* error);
    // Draws the window. Returns false once it was closed.
    bool draw();
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex, float time);
    void focus() { focusRequested_ = true; }
    bool save();  // the document's save (false and logged when the file could not be written)
    void onAssetsChanged();  // textures / custom node files changed: recompile the preview

    AssetId asset() const { return asset_; }
    bool dirty() const { return document_.dirty(); }
    bool focused() const { return focused_; }
    const std::string& title() const { return name_; }

private:
    // A node as the canvas drew it last frame: its ports with the resolved types.
    struct NodeInfo {
        const NodeDef* def = nullptr;
        std::vector<PortDef> ins, outs;
        std::vector<bool> inVisible;              // master node ports hidden by settings
        std::vector<PortType> inTypes, outTypes;  // dynamic ports resolved (colors, the search)
        std::vector<const OptionDef*> options;    // the option rows on the node
    };

    // --- actions (all go through these, so undo works)
    void changed();  // the graph was modified (undo step + recompile)
    // Only a value changed (an inline input, a property default, a texture): the preview gets
    // the new values at once when the value has a live slot, otherwise this is changed().
    void valueChanged(const std::string& reference);
    void commitUndo();
    bool write(std::string* error);  // the file, then what follows a save (import, preview)
    void restore(nlohmann::json doc);  // an undo / redo snapshot (the view stays)
    void undo();
    void redo();
    NodeId addNode(const std::string& type, ImVec2 graphPos);
    editor::CanvasView view() const { return {graph_.viewX, graph_.viewY, graph_.zoom}; }
    void setView(const editor::CanvasView& v) { graph_.viewX = v.x, graph_.viewY = v.y, graph_.zoom = v.zoom; }

    // --- the canvas
    void canvasNodes(std::vector<editor::CanvasNode>& nodes) override;
    void canvasLinks(std::vector<editor::CanvasLink>& links) override;
    void drawNodeWidgets(const editor::CanvasNode& node, const editor::CanvasNodeLayout& layout, float zoom) override;
    void moveNodes(const std::set<editor::CanvasNodeId>& nodes, float dx, float dy) override;
    void bringToFront(editor::CanvasNodeId node) override;
    bool connect(editor::CanvasPin output, editor::CanvasPin input) override;
    editor::CanvasPin detachInput(editor::CanvasPin input) override;
    void deleteLink(const editor::CanvasLink& link) override;
    void disconnectNodes(const std::set<editor::CanvasNodeId>& nodes) override;
    void deleteNodes(const std::set<editor::CanvasNodeId>& nodes) override;
    void copyNodes(const std::set<editor::CanvasNodeId>& nodes) override;
    std::set<editor::CanvasNodeId> paste(float x, float y) override;
    void requestUndo() override { undo(); }
    void requestRedo() override { redo(); }
    void requestSave() override {}  // Ctrl+S is the document's, in the whole window (AssetDocument::handleShortcuts)
    void openSearch(float x, float y, editor::CanvasPin pin) override { search_.open(x, y, pin); }
    void nodeClicked(editor::CanvasNodeId node, bool doubleClick) override;
    void nodeMenu(const std::set<editor::CanvasNodeId>& selection) override;
    void canvasDrop(float x, float y) override;
    void drawOverlay(ImVec2 min, ImVec2 max) override { drawPreviewOverlay(min, max); }

    // --- drawing
    void drawToolbar();
    void drawBlackboard();
    void drawEngineInputs();
    std::string nodeTitle(const Node& node) const;
    void drawInspector();
    void drawGraphSettings();
    void drawSubgraphSettings();
    bool usesSubgraph(uint64_t subgraph) const;
    void drawNodeSettings(Node& node);
    void drawPropertySettings(Property& property);
    bool drawInlineValue(Node& node, int input, const PortDef& port, PortType type, ImVec2 at, float width, float zoom);
    void drawSearchPopup();
    void drawPreviewOverlay(ImVec2 canvasMin, ImVec2 canvasMax);
    void drawCodeWindow();
    bool texturePicker(const char* id, uint64_t& texture);
    bool slangFilePicker(const char* id, std::string& hexId);
    std::vector<PortDef> visibleInputs(const Node& node, std::vector<bool>& visible) const;

    // --- helpers
    void requestCompile();
    void pollCompile();
    std::string errorOf(NodeId node) const;

    editor::EditorContext& context_;
    AssetId asset_;
    std::filesystem::path path_;
    std::string name_;
    std::string windowId_;
    Graph graph_;
    uint64_t revision_ = 0;  // grows with every change of the graph (what the preview is made of)
    bool open_ = true;
    bool focusRequested_ = true;
    bool focused_ = false;
    // the graph's history: Ctrl+Z / Ctrl+Y while the window has the focus (the editor's undo service)
    // undo of the graph, the unsaved marker, Ctrl+S, the question before unsaved changes are lost
    editor::AssetDocument document_;

    // canvas
    editor::NodeCanvas canvas_;
    editor::NodeSearch search_;
    std::map<NodeId, NodeInfo> info_;
    std::string selectedProperty_;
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

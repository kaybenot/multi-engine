#pragma once
// The VFX Graph window: one per open .vfx file.
//
//   left:   Blackboard (the effect's properties: exposed ones are set per VisualEffect and from
//           C#) and the Inspector (the selected context / block / operator, or the effect)
//   center: the canvas (me/editor/NodeCanvas.h, shared with the other graph windows). Contexts
//           are container nodes whose rows are their blocks, linked top to bottom by Flow (Spawn ->
//           Initialize -> Update -> Output); operators feed block and output values from the
//           side. "+ Add block" in a context adds a block, Space / right-click adds a context or an
//           operator, dragging a block's title moves it (also into another context).
//           Middle / right drag: pan, wheel: zoom, F: frame. Ctrl+C/V/D, Delete, Ctrl+Z/Y, Ctrl+S.
//   corner: the preview, playing the effect compiled in the background as you edit.
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "VfxCompiler.h"
#include "VfxGraph.h"
#include "VfxPreview.h"
#include "me/assets/AssetDatabase.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/NodeCanvas.h"
#include "me/editor/Undo.h"

namespace me::editor {
class EditorContext;
}

namespace me::vfxgraph {

using shadergraph::NodeDef;
using shadergraph::OptionDef;
using shadergraph::PortDef;
using shadergraph::Property;

class VfxGraphEditor : private editor::NodeCanvasHost {
public:
    VfxGraphEditor(editor::EditorContext& context, AssetId asset);
    ~VfxGraphEditor() override;

    bool load(std::string* error);
    bool draw();  // false once closed
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex, float time);
    void focus() { focusRequested_ = true; }
    bool save();  // the document's save (false and logged when the file could not be written)
    void onAssetsChanged();

    AssetId asset() const { return asset_; }
    bool dirty() const { return document_.dirty(); }
    bool focused() const { return focused_; }
    const std::string& title() const { return name_; }

private:
    // What the canvas was told about a node this frame (its widgets are drawn from it).
    struct NodeInfo {
        const NodeDef* def = nullptr;
        std::vector<PortDef> ins, outs;
        std::vector<PortType> inTypes, outTypes;  // dynamic ports resolved (operators)
        std::vector<const OptionDef*> options;    // the option rows, in the canvas's order
        bool form = false;                        // a context or a block (labels in a column)
    };

    // --- actions
    void changed();
    void valuesChanged();  // only property defaults: the preview takes them without a recompile
    void commitUndo();
    bool write(std::string* error);  // the file, then what follows a save (import, preview)
    void undo();
    void redo();
    NodeId addNode(const std::string& type, ImVec2 graphPos);
    NodeId addBlock(NodeId context, const std::string& type, int at = -1);
    void frameNodes(bool selectedOnly);
    ImVec2 freeSpot(float w, float h) const;  // graph coordinates: room for a w x h note in view, clear of the nodes when there is any
    void choicesChanged(Node& node, const std::vector<PortDef>& before);
    editor::CanvasView view() const { return {graph().viewX, graph().viewY, graph().zoom}; }
    void setView(const editor::CanvasView& v) { graph().viewX = v.x, graph().viewY = v.y, graph().zoom = v.zoom; }
    std::set<NodeId>& selection() { return canvas_.selection(); }

    // --- the canvas (NodeCanvasHost): contexts are containers whose rows are their blocks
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
    void drawOverlay(ImVec2 min, ImVec2 max) override;
    void addRowClicked(editor::CanvasNodeId node) override;
    bool canDropRow(editor::CanvasNodeId row, editor::CanvasNodeId container) override;
    void dropRow(editor::CanvasNodeId row, editor::CanvasNodeId container, int index) override;
    void drawBackground(ImVec2 min, ImVec2 max, float zoom) override;
    bool backgroundClicked(float x, float y, ImGuiMouseButton button, bool doubleClick) override;
    void extendBounds(float& minX, float& minY, float& maxX, float& maxY) override;
    float coveredRight() override { return showPreview_ ? previewWidth_ + 24.0f : 0.0f; }
    void describeNode(const Node& node, editor::CanvasNode& n);
    PortType pinType(editor::CanvasPin pin) const;

    // --- drawing
    void drawToolbar();
    void drawBlackboard();
    void drawInspector();
    void drawEffectSettings();
    void drawNodeSettings(Node& node);
    void drawPropertySettings(Property& p);
    void drawCanvas();
    void pushDownOverlaps();
    bool drawOption(Node& node, const OptionDef& o, float width, bool full);
    bool drawInlineValue(Node& node, int input, const PortDef& port, PortType type, ImVec2 at, float width);
    bool curveWidget(const char* id, std::string& text, ImVec2 size);
    bool gradientWidget(const char* id, std::string& text, ImVec2 size);
    bool assetPicker(const char* id, AssetType type, uint64_t& asset, float width);
    void drawSearchPopup();
    void drawBlockMenu();
    void drawPreviewPanel(ImVec2 canvasMin, ImVec2 canvasMax);
    void drawCodeWindow();
    std::vector<bool> inputVisibility(const Node& node, const std::vector<PortDef>& ins) const;
    std::string nodeTitle(const Node& node) const;

    // --- helpers
    void requestCompile();
    void pollCompile();
    std::string errorOf(NodeId node) const;
    vfx::PropertyOverrides propertyValues() const;
    Graph& graph() { return doc_.graph; }
    const Graph& graph() const { return doc_.graph; }

    editor::EditorContext& context_;
    AssetId asset_;
    std::filesystem::path path_;
    std::string name_;
    std::string windowId_;
    VfxDocument doc_;
    uint64_t revision_ = 0;  // grows with every change of the graph (what the preview is made of)
    bool open_ = true;
    bool focusRequested_ = true;
    bool focused_ = false;

    // the effect's history (the view stays where it is): Ctrl+Z / Ctrl+Y while the window has the focus
    void restoreSnapshot(const nlohmann::json& doc);
    // undo of the graph, the unsaved marker, Ctrl+S, the question before unsaved changes are lost
    editor::AssetDocument document_;

    editor::NodeCanvas canvas_;  // the selection (contexts, blocks, operators) is the canvas's
    std::map<NodeId, NodeInfo> info_;
    std::string selectedProperty_;
    editor::NodeSearch search_;  // contexts, operators, properties, engine inputs
    // block menu ("+ Add block" in a context)
    bool openBlockMenu_ = false;
    NodeId blockMenuContext_ = shadergraph::kNoNode;
    int blockMenuAt_ = -1;
    std::string blockSearch_;
    // inspector
    enum class InspectorTab { Effect, Node, Property } inspectorTab_ = InspectorTab::Effect;
    // curve / gradient editors
    int curveKey_ = -1, gradientKey_ = 0;

    // compile + preview
    VfxBackgroundCompiler compiler_;
    bool compileRequested_ = false;
    double compileAt_ = 0.0;
    VfxCompileResult result_;
    bool resultValid_ = false;
    std::map<NodeId, std::string> nodeErrors_;
    std::vector<std::string> graphErrors_;
    VfxPreview preview_;
    bool previewReady_ = false;
    bool showPreview_ = true;
    float previewWidth_ = 360.0f;
    bool showCode_ = false;
    int codeFile_ = 0;
    std::string eventName_ = "OnPlay";
    bool frameAfterLayout_ = true;  // frame the graph once laid out (on open, after Arrange)
    // sticky notes (drawn behind the canvas's nodes, handled here)
    int dragNote_ = -1;
    int editNote_ = -1;
    bool openNoteEditor_ = false;
    bool openNoteMenu_ = false;
    std::string noteText_;
    void drawNotes();
    void drawNotePopups();
    int noteAt(float x, float y) const;  // graph units
    // Popups opened from the canvas (curves, gradients, asset lists) use the normal UI size, not the zoom.
    void pushNormalUi();
    void popNormalUi();
    float uiFontSize_ = 0.0f, uiFrameRounding_ = 0.0f;
    ImVec2 uiFramePadding_, uiInnerSpacing_;
};

}  // namespace me::vfxgraph

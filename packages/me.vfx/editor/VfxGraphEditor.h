#pragma once
// The VFX Graph window: one per open .vfx file.
//
//   left:   Blackboard (the effect's properties: exposed ones are set per VisualEffect and from
//           C#) and the Inspector (the selected context / block / operator, or the effect)
//   center: the canvas. Contexts are columns of blocks linked top to bottom by Flow (Spawn ->
//           Initialize -> Update -> Output); operators feed block and output values from the
//           side. "+" under a context adds a block, Space / right-click adds a context or an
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
#include "me/editor/Undo.h"

namespace me::editor {
class EditorContext;
}

namespace me::vfxgraph {

using shadergraph::NodeDef;
using shadergraph::OptionDef;
using shadergraph::PortDef;
using shadergraph::Property;

class VfxGraphEditor {
public:
    VfxGraphEditor(editor::EditorContext& context, AssetId asset);
    ~VfxGraphEditor();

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
    struct PinRef {
        NodeId node = shadergraph::kNoNode;
        int port = -1;
        bool output = false;
        bool valid() const { return node != shadergraph::kNoNode && port >= 0; }
    };
    struct Pin {
        ImVec2 pos{-1e9f, -1e9f};
        ImVec2 dir{1, 0};  // where links leave / arrive (flow: down)
        bool visible = false;
    };
    struct Layout {
        ImVec2 min, max;  // screen rect (blocks: inside their context)
        float header = 0;
        std::vector<Pin> ins, outs;
        std::vector<PortDef> inDefs, outDefs;
        std::vector<PortType> inTypes, outTypes;
        const NodeDef* def = nullptr;
        ContextKind kind = ContextKind::None;
        NodeId context = shadergraph::kNoNode;  // blocks
        ImVec2 addMin, addMax;                  // contexts: the "+" (add block) button
        float bodyY = 0;                        // graph units: the first option / input row
        float rowX = 0, rowWidth = 0;           // graph units: where rows are drawn
        int optionRows = 0;
        std::vector<bool> inVisible;
        bool operatorNode = false;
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
    void deleteSelection();
    void copySelection();
    void paste(ImVec2 graphPos);
    void duplicateSelection();
    void frameNodes(bool selectedOnly);
    bool connect(const PinRef& a, const PinRef& b, std::string* why);
    void choicesChanged(Node& node, const std::vector<PortDef>& before);

    // --- drawing
    void drawToolbar();
    void drawBlackboard();
    void drawInspector();
    void drawEffectSettings();
    void drawNodeSettings(Node& node);
    void drawPropertySettings(Property& p);
    void drawCanvas();
    void layoutNodes();
    void pushDownOverlaps();
    int bodyRows(const Node& node, Layout& l) const;  // fills inVisible, optionRows
    void placeRows(const Node& node, Layout& l, float x, float y, float width);
    void drawContext(Node& node, Layout& l);
    bool drawBody(Node& node, Layout& l);
    void drawOperator(Node& node, Layout& l);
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
    ImVec2 toScreen(float x, float y) const;
    ImVec2 toGraph(ImVec2 s) const;
    PinRef pinAt(ImVec2 s) const;
    NodeId nodeAt(ImVec2 s) const;   // a context / operator (not a block)
    NodeId blockAt(ImVec2 s) const;  // a block under the cursor
    int linkAt(ImVec2 s) const;
    bool linkPoints(const shadergraph::Link& link, ImVec2& p0, ImVec2& d0, ImVec2& p3, ImVec2& d3) const;
    int dropIndex(NodeId context, float y) const;
    NodeId dropContext(ImVec2 s, NodeId block) const;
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

    ImVec2 canvasMin_, canvasMax_;
    std::map<NodeId, Layout> layout_;
    std::set<NodeId> selection_;
    std::string selectedProperty_;
    enum class Drag { None, Nodes, Link, Box, Pan, Block, Note } drag_ = Drag::None;
    PinRef dragPin_;
    NodeId dragBlock_ = shadergraph::kNoNode;
    ImVec2 dragStart_;
    bool rightDragged_ = false;
    int hoveredLink_ = -1;
    int menuLink_ = -1;
    // node search (contexts, operators, properties)
    bool openSearch_ = false;
    ImVec2 searchGraphPos_;
    PinRef searchPin_;
    std::string searchText_;
    int searchIndex_ = 0;
    // block menu ("+" under a context)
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
    // sticky notes
    int dragNote_ = -1;
    int editNote_ = -1;
    bool openNoteEditor_ = false;
    std::string noteText_;
    void drawNotes();
    // Popups opened from the canvas (curves, gradients, asset lists) use the normal UI size, not the zoom.
    void pushNormalUi();
    void popNormalUi();
    float uiFontSize_ = 0.0f, uiFrameRounding_ = 0.0f;
    ImVec2 uiFramePadding_, uiInnerSpacing_;
    int noteAt(ImVec2 s) const;
};

}  // namespace me::vfxgraph

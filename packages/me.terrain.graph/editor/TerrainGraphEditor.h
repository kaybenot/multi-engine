#pragma once
// The Terrain Graph window: one per open .terraingraph file.
//
//   left:   the selected node: its settings, a 2D view of what it computes (hillshaded heights
//           or a mask) and, for curve nodes, the curve's points; with nothing selected, the graph
//   center: the canvas (me/editor/NodeCanvas.h, the same as the Shader Graph's: right-click or
//           Space adds a node, drag from a pin connects, F frames, Ctrl+C/V/D, Delete, Ctrl+Z/Y,
//           Ctrl+S saves). Every node shows a thumbnail of its result.
//   top:    the terrain the previews are computed for (the selected one, or one using this
//           graph), live preview on it, the preview resolution, Generate.
//
// Previews run on another thread at a low resolution, a moment after the last edit; only the
// edited node and what follows it are computed again. The live preview shows the result on the
// terrain in the scene without keeping it; Generate makes it for real (full resolution, one undo
// step per terrain).
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "GraphPreview.h"
#include "TerrainGraph.h"
#include "me/assets/AssetDatabase.h"
#include "me/editor/NodeCanvas.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/Undo.h"

namespace me::editor {
class EditorContext;
}

namespace me::terraingraph {

class TerrainGraphEditor : private editor::NodeCanvasHost {
public:
    TerrainGraphEditor(editor::EditorContext& context, AssetId asset);
    ~TerrainGraphEditor() override;

    bool load(std::string* error);
    bool draw();  // false once closed
    void focus() { focusRequested_ = true; }
    bool save();  // the document's save (false and logged when the file could not be written)
    void filesChanged();  // heightmap files may have changed

    AssetId asset() const { return asset_; }
    const Graph& graph() const { return graph_; }
    bool dirty() const { return document_.dirty(); }
    const std::string& title() const { return name_; }

private:
    // ---- edits
    void changed();  // the graph changed: undo step, previews again
    void commitUndo();
    bool write(std::string* error);  // the file, then what follows a save (import, preview)
    void restore(nlohmann::json doc);
    NodeId addNode(const std::string& type, ImVec2 at);
    editor::CanvasView view() const { return {graph_.viewX, graph_.viewY, graph_.zoom}; }
    void setView(const editor::CanvasView& v) { graph_.viewX = v.x, graph_.viewY = v.y, graph_.zoom = v.zoom; }

    // ---- canvas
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
    void requestUndo() override;
    void requestRedo() override;
    void requestSave() override {}  // Ctrl+S is the document's, in the whole window (AssetDocument::handleShortcuts)
    void openSearch(float x, float y, editor::CanvasPin pin) override { search_.open(x, y, pin); }
    void nodeMenu(const std::set<editor::CanvasNodeId>& selection) override;

    // ---- panels
    void drawToolbar();
    void drawInspector();
    void drawNodeSettings(Node& node);
    bool drawCurve(Curve& curve);
    void drawSearchPopup();

    // ---- previews
    struct Target {  // what the previews are computed for
        uint32_t entity = 0;  // 0: a default area (no terrain)
        std::string name;
        EvalRequest request;
        const std::vector<float>* current = nullptr;
    };
    Target target() const;
    void requestPreview();
    void pollPreview();
    void stopLivePreview();
    void generateTerrains();

    editor::EditorContext& context_;
    AssetId asset_;
    std::filesystem::path path_;
    std::string name_, windowId_;
    Graph graph_;
    uint64_t revision_ = 0;  // grows with every change of the graph (what the preview is made of)
    bool open_ = true, focusRequested_ = true, focused_ = false;
    // the graph's history: Ctrl+Z / Ctrl+Y while the window has the focus (the editor's undo service)
    // undo of the graph, the unsaved marker, Ctrl+S, the question before unsaved changes are lost
    editor::AssetDocument document_;
    editor::NodeCanvas canvas_;
    editor::NodeSearch search_;

    // previews
    PreviewWorker worker_;
    std::unique_ptr<GraphImage> thumbnails_, view_;
    std::map<NodeId, int> slots_;  // thumbnail slot of each node
    std::map<NodeId, std::vector<const ParamDef*>> optionParams_;  // choices shown on the nodes
    std::set<NodeId> hasThumbnail_;
    std::map<NodeId, std::string> errors_;
    std::string graphError_;
    bool previewWanted_ = true;
    double previewAt_ = 0.0;
    uint64_t previewRevision_ = 0;  // the revision of the graph the last request was for
    NodeId viewNode_ = kNoNode;
    Range viewRange_;
    bool hillshade_ = true;
    int resolutionIndex_ = 1;   // 65, 129, 257
    uint32_t chosenTerrain_ = 0;  // 0: the selected one
    bool live_ = false;
    uint32_t liveEntity_ = 0;
    uint32_t requestedEntity_ = 0;  // the terrain of the preview being computed
    double lastMs_ = 0.0;
    size_t lastComputed_ = 0;
    std::string status_;
};

}  // namespace me::terraingraph

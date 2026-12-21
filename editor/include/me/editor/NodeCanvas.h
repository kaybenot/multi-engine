#pragma once
// A node graph canvas for the graph windows of packages (Shader Graph, Terrain Graph, ...): the
// grid, nodes with their ports, links, selection, dragging, zoom / pan, the node menu and the
// keyboard shortcuts. It knows nothing about what a graph means: the window (a NodeCanvasHost)
// describes its nodes and links every frame, draws the widgets inside the nodes and carries out
// what the canvas asks for (connect, delete, copy, paste, undo, ...).
//
//   mouse   left: select / drag nodes, drag from a pin: connect (drop on empty space: search for
//           a node to connect), drag a connected input: pick its link up, drag on empty space:
//           box select (Ctrl / Shift: add), Alt+click a link: delete it.
//           Middle / right drag (or Alt+left drag): pan. Wheel: zoom around the cursor.
//           Right-click: node menu, link menu or the node search.
//   keys    Space: node search. F: frame (the selection or everything). Delete / Backspace,
//           Ctrl+C / X / V / D, Ctrl+A, Ctrl+S (Ctrl+Z / Y: the editor's undo service, see me/editor/Undo.h).
//
// Container nodes (VFX Graph contexts): a node with `rows` holds a stack of rows (blocks), each with
// its own id, title, options and input pins (on the container's left edge), selected, dragged (by its
// title: to another place in the stack or into another container the host accepts) and given a menu
// on its own. "Flow" ports sit on the top (inputs) and bottom (outputs) edge and their links run top
// to bottom; a flow input keeps all its links.
// State machines (the Animator) use nodes without ports and edges from node to node (CanvasEdge):
//   mouse   drag from a node's edge handle (the dot on its right border) and drop on another node: an edge;
//           after NodeCanvas::beginEdge (a "make transition" menu item) a click on a node does the same.
//           Click an edge: select it (Ctrl / Shift: add), Alt+click: delete it, right-click: its menu.
//   keys    Delete / Backspace: the selected edges too. Escape: cancels an edge being made.
//
// Also here: the node search popup (NodeSearch), a JSON undo stack (JsonUndo) and clipboard
// helpers, which every graph window needs the same way.
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>

#include "me/editor/Colors.h"
#include <nlohmann/json.hpp>

namespace me::editor {

using CanvasNodeId = uint32_t;

// A port of a node: node id, port index (among the inputs or the outputs) and the side.
struct CanvasPin {
    CanvasNodeId node = 0;
    int port = -1;
    bool output = false;
    bool valid() const { return node != 0 && port >= 0; }
};

// Where the canvas looks (graph units) and how close. Graphs usually save it with the file.
struct CanvasView {
    float x = 0.0f, y = 0.0f, zoom = 1.0f;
};

struct CanvasPort {
    std::string name;
    ImU32 color = ui::portColor(ui::Port::Other);  // of its data type: ui::portColor
    bool visible = true;       // hidden inputs keep their index but take no row
    bool connected = false;    // filled pin
    float inlineWidth = 0.0f;  // graph units for a value widget after the name (unconnected inputs)
    // A flow port: an input on the node's top edge, an output on its bottom edge (links run top to
    // bottom). A flow input takes several links: dragging it starts a new link instead of picking one up.
    bool flow = false;
    bool arrow = false;  // drawn as an arrow instead of a circle (a row's output that starts a flow)
};

// One node as the host describes it each frame. Sizes are graph units (zoom 1).
struct CanvasNode {
    CanvasNodeId id = 0;
    float x = 0.0f, y = 0.0f;  // top-left
    std::string title;
    ImU32 header = ui::hueFill(ui::Hue::Gray);  // of its category: ui::hueFill (the title is drawn in Role::OnFill)
    std::vector<std::string> options;  // rows above the ports: a label, the host draws the widget
    float optionWidth = 130.0f;        // room for an option's widget after its label
    std::vector<CanvasPort> ins, outs;
    float minWidth = 130.0f;
    float bodyHeight = 0.0f;  // free space under the ports (a thumbnail), drawn by the host
    bool marked = false;      // a dot in the header (e.g. the previewed node)
    std::string description;  // tooltip of the header
    std::string error;        // red border + tooltip

    // --- form layout and containers (VFX contexts); a node without them is drawn as above
    float headerHeight = 0.0f;  // graph units; 0: the default
    float titleScale = 1.0f;    // of the title's font
    // > 0: a form of fixed width (minWidth): option and input labels in a column on the left, their
    // widgets from `labelColumn` (graph units) to the right edge; input pins on the left edge.
    float labelColumn = 0.0f;
    // Rows stacked under the node's own options and inputs (blocks of a context), top to bottom. A row
    // is described like a node (id unique among nodes and rows, title, header: the stripe on its left
    // edge, options, ins, outs on the right of its title, description, error) and laid out like the form.
    std::vector<CanvasNode> rows;
    std::string addRowLabel;  // not empty: a button under the rows (NodeCanvasHost::addRowClicked)
    bool disabled = false;    // a row drawn dimmed (switched off)
    // (state machines, see CanvasEdge)
    bool edgeHandle = false;  // a handle on the right border: drag from it to another node to make an edge
    ImU32 ring = 0;           // a ring around the node (play mode: the active state); 0: none
    float progress = -1.0f;   // a bar along the bottom, 0..1 (play mode: how far the state is); < 0: none
};

struct CanvasLink {
    CanvasPin from, to;  // an output and an input
    ImU32 color = ui::portColor(ui::Port::Other);
};

// A directed edge from one node to another (a state machine's transition), for nodes without ports: a straight
// line from border to border with an arrow at its end. Several edges between the same two nodes are drawn side by
// side; the ones going back are on the other side.
struct CanvasEdge {
    uint32_t key = 0;  // the host's id (unique among the edges of a frame): selection and the host's calls use it
    CanvasNodeId from = 0, to = 0;  // from == to: a loop over the node
    ImU32 color = 0;                // 0: the theme's
    std::string description;        // tooltip
};

// Screen positions of a node after layout (what the host needs to place its widgets).
struct CanvasNodeLayout {
    ImVec2 min, max;
    float header = 0.0f;
    std::vector<ImVec2> inPins, outPins;   // by port index; hidden inputs are far off screen
    std::vector<ImVec2> inValues;          // where an input's inline value starts (left, center y)
    std::vector<ImVec2> optionWidgets;     // where an option row's widget starts (left, center y)
    std::vector<float> optionWidths;       // its width on screen
    ImVec2 bodyMin, bodyMax;               // the free space under the ports
    std::vector<float> inWidths;           // form layout: an input's value widget width on screen
    ImVec2 addMin, addMax;                 // containers: the add-row button (where it would be when there is none)
};

// Where a row dragged to `y` lands in a container whose rows have their middles at `rowMiddles`
// (top to bottom): its index in the list after the row is taken out of it (`movingFrom`: the row's
// index in this list, -1 when it comes from another container).
int canvasRowDropIndex(const std::vector<float>& rowMiddles, float y, int movingFrom);

// What a graph window does for the canvas. Node ids are the host's; 0 is "no node".
class NodeCanvasHost {
public:
    virtual ~NodeCanvasHost() = default;

    // --- describe (every frame)
    virtual void canvasNodes(std::vector<CanvasNode>& nodes) = 0;  // in draw order: the last is on top
    virtual void canvasLinks(std::vector<CanvasLink>& links) = 0;
    // Widgets inside a node (option rows, inline values, the body), drawn at the canvas zoom
    // (font and paddings are already scaled); the node's id is pushed on the ImGui id stack.
    virtual void drawNodeWidgets(const CanvasNode& node, const CanvasNodeLayout& layout, float zoom) {
        (void)node, (void)layout, (void)zoom;
    }

    // --- edits
    virtual void moveNodes(const std::set<CanvasNodeId>& nodes, float dx, float dy) = 0;
    virtual void bringToFront(CanvasNodeId node) = 0;
    // A link from an output to an input was dropped. Logs why when it cannot be made.
    virtual bool connect(CanvasPin output, CanvasPin input) = 0;
    // Removes the link into an input and returns the output it came from (invalid: none).
    virtual CanvasPin detachInput(CanvasPin input) = 0;
    virtual void deleteLink(const CanvasLink& link) = 0;
    virtual void disconnectNodes(const std::set<CanvasNodeId>& nodes) = 0;
    virtual void deleteNodes(const std::set<CanvasNodeId>& nodes) = 0;
    virtual void copyNodes(const std::set<CanvasNodeId>& nodes) = 0;
    // Pastes the clipboard at a graph position; returns the new nodes (selected after).
    virtual std::set<CanvasNodeId> paste(float x, float y) = 0;
    // The canvas no longer sends Ctrl+Z / Ctrl+Y here: the window binds its undo stack (me/editor/Undo.h) and the
    // editor's undo service handles the keys. Kept for toolbar buttons and older packages.
    virtual void requestUndo() = 0;
    virtual void requestRedo() = 0;
    virtual void requestSave() = 0;

    // --- events
    // The node search should open at a graph position (to connect the new node to `pin` when valid).
    virtual void openSearch(float x, float y, CanvasPin pin) = 0;
    virtual void nodeClicked(CanvasNodeId node, bool doubleClick) { (void)node, (void)doubleClick; }
    virtual void nodeMenu(const std::set<CanvasNodeId>& selection) { (void)selection; }  // extra items of the node menu
    virtual void canvasDrop(float x, float y) { (void)x, (void)y; }  // inside a drag & drop target over the canvas
    virtual void drawOverlay(ImVec2 min, ImVec2 max) { (void)min, (void)max; }  // over the canvas, in its child window

    // --- containers (rows), the host's own things on the canvas. Rows' ids come in the selection,
    // nodeClicked, nodeMenu, copyNodes, deleteNodes and disconnectNodes like nodes' ids.
    virtual void addRowClicked(CanvasNodeId node) { (void)node; }
    // May `row` be dropped into `container` (its own one included)?
    virtual bool canDropRow(CanvasNodeId row, CanvasNodeId container) { (void)row, (void)container; return false; }
    // A row was dragged to `index` of the container's rows (counted without the row itself).
    virtual void dropRow(CanvasNodeId row, CanvasNodeId container, int index) { (void)row, (void)container, (void)index; }
    // Behind the links and nodes (sticky notes, a hint on an empty graph), in the canvas's child window.
    virtual void drawBackground(ImVec2 min, ImVec2 max, float zoom) { (void)min, (void)max, (void)zoom; }
    // A click on empty space (no node, row, pin or link) at a graph position. True: the host took it
    // (no box selection, no node search on a right click).
    virtual bool backgroundClicked(float x, float y, ImGuiMouseButton button, bool doubleClick) {
        (void)x, (void)y, (void)button, (void)doubleClick;
        return false;
    }
    // Grows the graph-unit bounds that frame() fits when it frames everything (the host's own things).
    virtual void extendBounds(float& minX, float& minY, float& maxX, float& maxY) { (void)minX, (void)minY, (void)maxX, (void)maxY; }
    virtual float coveredRight() { return 0.0f; }  // screen pixels on the canvas's right edge an overlay covers (frame() avoids them)
    // --- state machines: edges from node to node (CanvasEdge); graphs with ports need none of these
    virtual void canvasEdges(std::vector<CanvasEdge>& edges) { (void)edges; }  // every frame
    // An edge was drawn from one node to another (`from` != `to`). Logs why when it cannot be made.
    virtual bool connectNodes(CanvasNodeId from, CanvasNodeId to) {
        (void)from, (void)to;
        return false;
    }
    virtual void deleteEdges(const std::set<uint32_t>& edges) { (void)edges; }
    virtual void edgeMenu(uint32_t edge) { (void)edge; }  // extra items of an edge's menu (above Delete)
};

class NodeCanvas {
public:
    // Draws the canvas in the rest of the current window. `focused`: the graph window has the
    // keyboard (shortcuts work).
    void draw(NodeCanvasHost& host, CanvasView& view, bool focused);

    std::set<CanvasNodeId>& selection() { return selection_; }
    const std::set<CanvasNodeId>& selection() const { return selection_; }
    // A mouse interaction is going on (an undo step should wait until it ends).
    bool interacting() const { return drag_ != Drag::None; }
    const CanvasNodeLayout* layout(CanvasNodeId node) const;
    // A port as the host described it last frame.
    const CanvasPort* port(CanvasPin pin) const;
    // Frames the selected nodes (or all) in the view.
    void frame(CanvasView& view, bool selectedOnly) const;
    ImVec2 center(const CanvasView& view) const;  // graph position at the middle of the canvas
    ImVec2 toGraph(const CanvasView& view, ImVec2 screen) const;
    ImVec2 toScreen(const CanvasView& view, float x, float y) const;
    ImVec2 canvasMin() const { return min_; }
    ImVec2 canvasMax() const { return max_; }
    // false: widgets on the canvas never take keyboard navigation (Space would press the last clicked button).
    void setKeyboardNav(bool on) { keyboardNav_ = on; }
    bool draggingRow() const { return drag_ == Drag::Row; }

    // --- state machines (CanvasEdge)
    std::set<uint32_t>& edgeSelection() { return edgeSelection_; }  // by CanvasEdge::key
    const std::set<uint32_t>& edgeSelection() const { return edgeSelection_; }
    // An edge from this node follows the mouse until the next click: on another node it is made
    // (NodeCanvasHost::connectNodes); elsewhere, or Escape, cancels it.
    void beginEdge(CanvasNodeId from) { edgeFrom_ = from, edgeClick_ = true; }
    void cancelEdge() { edgeFrom_ = 0, edgeClick_ = false; }
    bool makingEdge() const { return edgeFrom_ != 0; }

private:
    enum class Drag { None, Nodes, Link, Box, Pan, Row, Edge };
    void layoutNodes(const CanvasView& view);
    CanvasPin pinAt(ImVec2 screen, float zoom) const;
    CanvasNodeId nodeAt(ImVec2 screen) const;
    int linkAt(ImVec2 screen, float zoom) const;
    void drawNode(NodeCanvasHost& host, const CanvasNode& node, const CanvasNodeLayout& l, float zoom);

    std::vector<CanvasNode> nodes_;
    std::vector<CanvasLink> links_;
    std::map<CanvasNodeId, CanvasNodeLayout> layout_;
    std::map<CanvasNodeId, size_t> index_;  // node id -> position in nodes_
    std::set<CanvasNodeId> selection_;
    ImVec2 min_, max_;
    Drag drag_ = Drag::None;
    CanvasPin dragPin_;
    ImVec2 dragStart_;
    bool rightDragged_ = false;
    int hoveredLink_ = -1;
    int menuLink_ = -1;

    // --- containers (rows), flow ports
    int layoutForm(const CanvasNode& node, CanvasNodeLayout& l, float x, float y, float width, float labelColumn, const CanvasView& view);
    void layoutContainer(const CanvasNode& node, CanvasNodeLayout& l, const CanvasView& view);
    void drawContainer(NodeCanvasHost& host, const CanvasNode& node, const CanvasNodeLayout& l, float zoom);
    void drawFormPins(const CanvasNode& node, const CanvasNodeLayout& l, float labelX, float zoom);
    bool linkEnds(const CanvasLink& link, ImVec2& p0, ImVec2& d0, ImVec2& p3, ImVec2& d3) const;
    CanvasNodeId rowAt(ImVec2 screen) const;
    const CanvasNode* find(CanvasNodeId id) const;  // a node or a row (as described this frame)
    // Where the dragged row would land: the container, its index there (canvasRowDropIndex) and the
    // index among the rows as they are now (for the marker). False: nowhere.
    bool rowDrop(ImVec2 screen, CanvasNodeId& container, int& index, int& before) const;
    std::map<CanvasNodeId, const CanvasNode*> all_;  // nodes and rows (into nodes_)
    std::map<CanvasNodeId, CanvasNodeId> rowParent_;  // row -> its container
    NodeCanvasHost* host_ = nullptr;                   // of the last draw (frame() asks it)
    CanvasNodeId dragRow_ = 0;
    bool keyboardNav_ = true;
    // state machines (CanvasEdge)
    struct EdgeShape {
        ImVec2 a, b;           // start and end on the nodes' borders (a loop: its two ends on the top border)
        bool loop = false;
        bool visible = false;  // both nodes exist
    };
    void layoutEdges(float zoom);
    int edgeAt(ImVec2 screen) const;
    CanvasNodeId edgeHandleAt(ImVec2 screen, float zoom) const;
    void drawEdges(float zoom, ImVec2 mouse);
    void drawNodeMarkers(const CanvasNode& node, const CanvasNodeLayout& l, float zoom);
    void finishEdge(NodeCanvasHost& host, CanvasNodeId target);
    std::vector<CanvasEdge> edges_;
    std::vector<EdgeShape> edgeShapes_;  // by index in edges_
    std::set<uint32_t> edgeSelection_;
    int hoveredEdge_ = -1;
    int64_t menuEdge_ = -1;  // the key of the edge whose menu is open
    CanvasNodeId edgeFrom_ = 0;  // an edge being made from this node
    bool edgeClick_ = false;     // ... by beginEdge (ends with a click), not by dragging a handle
};

// The node search: a popup with a filter field and the matches (by name, category and keywords;
// browsed by category while the filter is empty). Arrow keys + Enter pick one.
struct NodeSearchEntry {
    std::string label;
    std::string category;
    std::string description;
    std::vector<std::string> keywords;
    std::string key;  // unique among the entries (ImGui ids)
};

class NodeSearch {
public:
    void open(float x, float y, CanvasPin pin);  // at a graph position; at the mouse on screen
    bool isOpen() const;
    float x() const { return x_; }
    float y() const { return y_; }
    CanvasPin pin() const { return pin_; }
    // Draws the popup (call every frame). Returns the index of the picked entry, or -1.
    // `expandAll`: categories start open (the list is already filtered by a pending link).
    int draw(const char* id, const std::vector<NodeSearchEntry>& entries, bool expandAll);

private:
    bool openRequested_ = false;
    bool open_ = false;
    float x_ = 0, y_ = 0;
    CanvasPin pin_;
    std::string text_;
    int index_ = 0;
};

// Deprecated: use SnapshotUndo (me/editor/Undo.h), which is bound to its window and gets Ctrl+Z / Ctrl+Y from the
// editor's undo service. Kept for packages built against older SDKs.
// Undo / redo of a document kept as JSON snapshots: one step per finished interaction.
//   reset(doc) after loading; markChanged() on every edit; commit(doc) once the interaction is
//   over (or before saving); undo(doc) / redo(doc) replace `doc` with the snapshot to load.
class JsonUndo {
public:
    void reset(nlohmann::json current);
    void markChanged() { pending_ = true; }
    bool pending() const { return pending_; }
    void commit(const nlohmann::json& current);
    bool canUndo() const { return !undo_.empty() || pending_; }
    bool canRedo() const { return !redo_.empty(); }
    // `doc` is the document now (with uncommitted edits); on true it holds the one to load.
    bool undo(nlohmann::json& doc);
    bool redo(nlohmann::json& doc);

private:
    std::vector<nlohmann::json> undo_, redo_;
    nlohmann::json committed_;
    bool pending_ = false;
    size_t limit_ = 200;
};

// Nodes on the clipboard: text that starts with a tag (so another graph type's nodes or plain
// text are not pasted).
void copyGraphClipboard(const char* tag, const nlohmann::json& data);
bool readGraphClipboard(const char* tag, nlohmann::json& out);

}  // namespace me::editor

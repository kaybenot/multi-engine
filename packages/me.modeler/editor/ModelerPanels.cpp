// Modeler UI: the Modeler window (docked next to the Inspector), the modeler's tools in the Scene view's palette with
// their options, and the panels drawn over the scene view (the selection's operations, the last operation's values,
// hints).
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include <imgui.h>
#include <imgui_internal.h>

#include "Modeler.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/physics/PhysicsComponents.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/World.h"

namespace me::editor {

using namespace me::modeler;

namespace {

struct ToolInfo {
    Tool tool;
    ModelerIcon icon;
    const char* name;  // English
    const char* key;
    const char* hint;
};

const std::vector<ToolInfo>& objectTools() {
    static const std::vector<ToolInfo> tools = {
        {Tool::Select, ModelerIcon::Select, TR_NOOP("Select"), "Esc", TR_NOOP("Select and move objects (the editor's gizmo).")},
        {Tool::Box, ModelerIcon::Box, TR_NOOP("Box"), "B", TR_NOOP("Drag the base, then move the mouse up for the height and click.")},
        {Tool::Cylinder, ModelerIcon::Cylinder, TR_NOOP("Cylinder"), "C", TR_NOOP("Click the center, drag the radius, then set the height.")},
        {Tool::Cone, ModelerIcon::Cone, TR_NOOP("Cone"), nullptr, TR_NOOP("Click the center, drag the radius, then set the height.")},
        {Tool::Sphere, ModelerIcon::Sphere, TR_NOOP("Sphere"), nullptr, TR_NOOP("Click the center and drag the radius.")},
        {Tool::Stairs, ModelerIcon::Stairs, TR_NOOP("Stairs"), "T", TR_NOOP("Drag from the bottom of the stairs to the top, then set the height.")},
        {Tool::Ramp, ModelerIcon::Ramp, TR_NOOP("Ramp"), nullptr, TR_NOOP("Drag from the bottom of the ramp to the top, then set the height.")},
        {Tool::Arch, ModelerIcon::Arch, TR_NOOP("Arch"), nullptr, TR_NOOP("Drag along the wall (the longer side), then set the height.")},
        {Tool::Door, ModelerIcon::Door, TR_NOOP("Wall with opening"), nullptr, TR_NOOP("Drag along the wall, then set the height. The opening's size is in the Modeler window.")},
        {Tool::Plane, ModelerIcon::Plane, TR_NOOP("Plane"), nullptr, TR_NOOP("Drag a rectangle (a floor without thickness).")},
        {Tool::Pipe, ModelerIcon::Pipe, TR_NOOP("Pipe"), nullptr, TR_NOOP("Click the center, drag the radius, then set the height.")},
        {Tool::Torus, ModelerIcon::Torus, TR_NOOP("Torus"), nullptr, TR_NOOP("Click the center and drag the radius.")},
        {Tool::Polygon, ModelerIcon::Polygon, TR_NOOP("Draw shape"), "N", TR_NOOP("Click the corners of a floor plan, click the first one (or Enter) to close it, then set the height.")},
        {Tool::Cut, ModelerIcon::Cut, TR_NOOP("Cut opening"), nullptr, TR_NOOP("Drag a rectangle on a face: a hole through the object (doors, windows).")},
        {Tool::Measure, ModelerIcon::Measure, TR_NOOP("Measure"), "U", TR_NOOP("Click two points (corners snap).")},
        {Tool::Paint, ModelerIcon::Paint, TR_NOOP("Paint"), "G", TR_NOOP("Click faces to give them the palette's color. Shift+click: the whole object.")},
    };
    return tools;
}

const std::vector<ToolInfo>& editTools() {
    static const std::vector<ToolInfo> tools = {
        {Tool::Select, ModelerIcon::Select, TR_NOOP("Select"), "Esc", TR_NOOP("Click, Shift+click, drag a rectangle. Shift+drag the gizmo: extrude.")},
        {Tool::Knife, ModelerIcon::Knife, TR_NOOP("Knife"), "K", TR_NOOP("Click a point on one edge, then on another edge of the same face.")},
        {Tool::LoopCut, ModelerIcon::LoopCut, TR_NOOP("Loop cut"), "L", TR_NOOP("Click an edge: a new loop across the ring of faces it crosses.")},
        {Tool::Paint, ModelerIcon::Paint, TR_NOOP("Paint"), "G", TR_NOOP("Click faces to give them the palette's color.")},
    };
    return tools;
}

const ToolInfo* infoOf(Tool t) {
    for (const auto* list : {&objectTools(), &editTools()})
        for (const ToolInfo& i : *list)
            if (i.tool == t) return &i;
    return nullptr;
}

ShapeKind kindOfTool(Tool t) {
    switch (t) {
        case Tool::Cylinder: return ShapeKind::Cylinder;
        case Tool::Cone: return ShapeKind::Cone;
        case Tool::Sphere: return ShapeKind::Sphere;
        case Tool::Stairs: return ShapeKind::Stairs;
        case Tool::Ramp: return ShapeKind::Ramp;
        case Tool::Arch: return ShapeKind::Arch;
        case Tool::Plane: return ShapeKind::Plane;
        case Tool::Door: return ShapeKind::Door;
        case Tool::Pipe: return ShapeKind::Pipe;
        case Tool::Torus: return ShapeKind::Torus;
        case Tool::Polygon: return ShapeKind::Prism;
        default: return ShapeKind::Box;
    }
}
bool isShape(Tool t) { return t >= Tool::Box && t <= Tool::Polygon; }

std::string tipFor(const ToolInfo& i) {
    std::string s = tr(i.name);
    if (i.key) s += std::string("  (") + i.key + ")";
    s += "\n";
    s += tr(i.hint);
    return s;
}

// A floating panel over the scene view at `pos` (its size from the last frame aligns it).
std::unordered_map<std::string, ImVec2> g_panelSizes;
bool beginPanel(const char* id, ImVec2 pos, ImVec2 align = ImVec2(0, 0)) {
    const ImVec2 last = g_panelSizes.count(id) ? g_panelSizes[id] : ImVec2(0, 0);
    ImGui::SetCursorScreenPos(ImVec2(std::floor(pos.x - last.x * align.x), std::floor(pos.y - last.y * align.y)));
    ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
    bg.w = 0.95f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ::me::editor::ui::rounding(::me::editor::ui::Shape::Card));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5, 5));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3, 3));
    const bool open = ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_Borders,
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings);
    return open;
}
void endPanel(const char* id) {
    g_panelSizes[id] = ImGui::GetWindowSize();
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

// (data: the color of a prototype material)
void colorSwatch(uint32_t c, float size) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* d = ImGui::GetWindowDrawList();
    d->AddRectFilled(p, ImVec2(p.x + size, p.y + size), IM_COL32(c & 255, (c >> 8) & 255, (c >> 16) & 255, 255), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame));
    // the checker of prototype textures, faintly
    const float h = size * 0.5f;
    d->AddRectFilled(p, ImVec2(p.x + h, p.y + h), ui::color(ui::Role::PictureShade, 0.11f), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame), ImDrawFlags_RoundTopLeft);
    d->AddRectFilled(ImVec2(p.x + h, p.y + h), ImVec2(p.x + size, p.y + size), ui::color(ui::Role::PictureShade, 0.11f), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame), ImDrawFlags_RoundBottomRight);
    ImGui::Dummy(ImVec2(size, size));
}

const char* modeName(ElementMode m) {
    switch (m) {
        case ElementMode::Vertex: return TR_NOOP("Vertex");
        case ElementMode::Edge: return TR_NOOP("Edge");
        case ElementMode::Face: return TR_NOOP("Face");
        default: return TR_NOOP("Object");
    }
}

}  // namespace

// ============================================================================ the palette

namespace {
constexpr const char* kShapeToolId = "me.modeler.shape";
constexpr const char* kCutToolId = "me.modeler.cut";
constexpr const char* kMeasureToolId = "me.modeler.measure";
constexpr const char* kPaintToolId = "me.modeler.paint";
constexpr const char* kEditToolId = "me.modeler.edit";
bool isModelerTool(const std::string& id) { return id.rfind("me.modeler.", 0) == 0; }
}  // namespace

void ModelerEditor::registerPaletteTools(ScenePalette& palette) {
    auto notPlaying = [this] { return !context_->playSession(); };
    // shapes: one tool, the shape picked in its options (B, C, T, N pick one directly)
    PaletteTool shape;
    shape.id = kShapeToolId;
    shape.group = TR_NOOP("Modeler");
    shape.label = TR_NOOP("Draw shape");
    shape.tooltip = TR_NOOP("Draw graybox shapes in the scene: the shape is picked in the tool's options (B box, C cylinder, T stairs, N floor plan).");
    shape.shortcut = "B";
    shape.drawIcon = [this](ImDrawList* d, ImVec2 c, float size, ImU32 color) {
        const ToolInfo* info = infoOf(isShape(tool_) ? tool_ : lastShape_);
        drawModelerIcon(d, info ? info->icon : ModelerIcon::Box, c, size, color);
    };
    shape.available = notPlaying;
    shape.activate = [this] {
        if (editing()) endEdit();
        if (!isShape(tool_)) tool_ = lastShape_, draw_ = {};
    };
    shape.deactivate = [this] {
        if (!editing() && isShape(tool_)) tool_ = Tool::Select, draw_ = {};
    };
    shape.scene = [this](SceneToolInput& view) { objectTool(view); };
    shape.options = [this] { drawShapeOptions(); };
    palette.add(std::move(shape));

    // cut, measure, paint: one tool each
    struct Simple {
        const char* id;
        Tool tool;
        const char* key;
    };
    static const Simple kSimple[] = {{kCutToolId, Tool::Cut, nullptr}, {kMeasureToolId, Tool::Measure, "U"}, {kPaintToolId, Tool::Paint, "G"}};
    for (const Simple& sm : kSimple) {
        const ToolInfo* info = infoOf(sm.tool);
        PaletteTool t;
        t.id = sm.id;
        t.group = TR_NOOP("Modeler");
        t.label = info->name;
        t.tooltip = info->hint;
        if (sm.key) t.shortcut = sm.key;
        t.drawIcon = [icon = info->icon](ImDrawList* d, ImVec2 c, float size, ImU32 color) { drawModelerIcon(d, icon, c, size, color); };
        t.available = notPlaying;
        t.activate = [this, tool = sm.tool] {
            if (editing()) endEdit();
            if (tool_ != tool) tool_ = tool, draw_ = {};
        };
        t.deactivate = [this, tool = sm.tool] {
            if (!editing() && tool_ == tool) tool_ = Tool::Select, draw_ = {};
        };
        t.scene = [this](SceneToolInput& view) { objectTool(view); };
        if (sm.tool == Tool::Paint) t.options = [this] { drawPalette(); };
        if (sm.tool == Tool::Measure) t.options = [this] {
            ui::hint(tr(infoOf(Tool::Measure)->hint));
            if (!draw_.measure.empty() && ui::button(tr("Clear"))) draw_.measure.clear();
        };
        palette.add(std::move(t));
    }

    // editing points, edges and faces of the selected graybox object
    PaletteTool edit;
    edit.id = kEditToolId;
    edit.group = TR_NOOP("Modeler");
    edit.label = TR_NOOP("Edit mesh");
    edit.tooltip = TR_NOOP("Edit the points, edges and faces of the selected graybox object (1, 2, 3: vertex, edge, face). An imported model is converted first.");
    edit.shortcut = "Tab";
    edit.drawIcon = [](ImDrawList* d, ImVec2 c, float size, ImU32 color) { drawModelerIcon(d, ModelerIcon::Face, c, size, color); };
    edit.available = [this] {
        if (context_->playSession()) return false;
        const EntityId e = context_->selectedEntity();
        return editing() || meshOf(e) != 0 || modelOf(e) != 0;
    };
    edit.unavailableHint = TR_NOOP("Select a graybox object or a model.");
    edit.activate = [this] {
        if (editing()) return;
        tool_ = Tool::Select;
        draw_ = {};
        const EntityId e = context_->selectedEntity();
        if (meshOf(e)) beginEdit(e, ElementMode::Face);
        else if (const AssetId model = modelOf(e); model && context_->assets().find(model)) openConvert(model, e);
        if (!editing()) context_->scenePalette()->activateDefault();  // a model to convert first: the dialog asks
    };
    edit.deactivate = [this] {
        if (editing()) endEdit();
        tool_ = Tool::Select;
        knife_ = {};
    };
    edit.scene = [this](SceneToolInput& view) { editTool(view); };
    edit.options = [this] { drawEditOptions(); };
    palette.add(std::move(edit));
}

void ModelerEditor::syncPalette() {
    ScenePalette* palette = context_->scenePalette();
    if (!palette) return;
    const char* wanted = editing()              ? kEditToolId
                         : isShape(tool_)       ? kShapeToolId
                         : tool_ == Tool::Cut   ? kCutToolId
                         : tool_ == Tool::Measure ? kMeasureToolId
                         : tool_ == Tool::Paint ? kPaintToolId
                                                : nullptr;
    if (isShape(tool_)) lastShape_ = tool_;
    const std::string& active = palette->active();
    if (wanted) {
        if (active != wanted && !palette->activate(wanted)) {  // not available (play mode): the modeler gives up the tool
            if (editing()) endEdit();
            tool_ = Tool::Select;
            draw_ = {};
        }
    } else if (isModelerTool(active)) {
        palette->activateDefault();
    }
}

// The Draw shape tool's options: which shape, its settings.
void ModelerEditor::drawShapeOptions() {
    const float b = ImGui::GetFrameHeight() * 1.45f;
    const int perRow = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / (b + ImGui::GetStyle().ItemSpacing.x)));
    int n = 0;
    for (const ToolInfo& t : objectTools()) {
        if (!isShape(t.tool)) continue;
        if (n++ % perRow) ImGui::SameLine();
        ImGui::PushID(static_cast<int>(t.tool));
        if (iconButton("##shape", t.icon, tipFor(t).c_str(), tool_ == t.tool, b)) tool_ = lastShape_ = t.tool, draw_ = {};
        ImGui::PopID();
    }
    const Tool shapeTool = isShape(tool_) ? tool_ : lastShape_;
    if (const ToolInfo* info = infoOf(shapeTool)) {
        ImGui::TextUnformatted(tr(info->name));
        ui::hint(tr(info->hint));
    }
    ui::hint(tr("Shape settings (and the size of a single click):"));
    drawShapeParams(shapeDefaults(kindOfTool(shapeTool)), false);
}

// The Edit mesh tool's options: the kind of element, the tools of edit mode.
void ModelerEditor::drawEditOptions() {
    const ElementMode modes[] = {ElementMode::Vertex, ElementMode::Edge, ElementMode::Face};
    const ModelerIcon icons[] = {ModelerIcon::Vertex, ModelerIcon::Edge, ModelerIcon::Face};
    const char* keys[] = {"1", "2", "3"};
    const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3.0f;
    for (int i = 0; i < 3; ++i) {
        if (i) ImGui::SameLine();
        const std::string tip = std::string(tr(modeName(modes[i]))) + "  (" + keys[i] + ")";
        if (iconTextButton(tr(modeName(modes[i])), icons[i], tip.c_str(), mode_ == modes[i], w) && mode_ != modes[i]) setMode(modes[i]);
    }
    const float b = ImGui::GetFrameHeight() * 1.45f;
    for (size_t i = 0; i < editTools().size(); ++i) {
        const ToolInfo& t = editTools()[i];
        if (i) ImGui::SameLine();
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(t.tool == Tool::LoopCut && mode_ == ElementMode::Vertex);
        if (iconButton("##editTool", t.icon, tipFor(t).c_str(), tool_ == t.tool, b)) tool_ = t.tool, knife_ = {};
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    if (const ToolInfo* info = infoOf(tool_)) ui::hint(tr(info->hint));
    if (tool_ == Tool::Paint) drawPalette();
    ui::hint(tr("Tab or Esc (nothing selected): back to the objects. The operations are in the Modeler window and over the view."));
}

// ============================================================================ panels over the scene view

std::string ModelerEditor::hintText() const {
    if (modal_.op != ModalOp::None) return {};
    if (editing()) {
        if (tool_ == Tool::Knife) return tr(knife_.started ? "Click a point on another edge of the same face (Esc: stop)" : "Click a point on an edge to start the cut");
        if (tool_ == Tool::LoopCut) return tr("Click an edge: a loop across its ring of faces");
        if (tool_ == Tool::Paint) return tr("Click faces to paint them");
        return {};
    }
    if (tool_ == Tool::Select) return {};
    if (isShape(tool_)) {
        switch (draw_.stage) {
            case 0: return tr(infoOf(tool_)->hint);
            case 1: return tr("Drag or click the opposite corner (Ctrl: no snapping)");
            case 2: return tr("Move the mouse up or down for the height, click to finish (Esc: cancel)");
            case 3: return tr("Click the corners; click the first one or press Enter to close (Backspace: undo a corner)");
            default: break;
        }
    }
    if (const ToolInfo* i = infoOf(tool_)) return tr(i->hint);
    return {};
}

void ModelerEditor::drawViewportPanels(const SceneToolInput& view) {
    const float fs = ImGui::GetFontSize();
    // ---- edit mode: what is selected, and what can be done with it
    if (editing() && modal_.op == ModalOp::None) {
        PolyMesh* m = editMesh();
        // right of the Scene view's tool palette
        if (m && beginPanel("##modelerSelection", ImVec2(view.origin.x + view.paletteWidth + 8, view.origin.y + 8))) {
            std::string text;
            if (mode_ == ElementMode::Face) text = trf("{} of {} faces", sel_.faces.size(), m->faces.size());
            else if (mode_ == ElementMode::Edge) text = trf("{} edges", sel_.edges.size());
            else text = trf("{} of {} points", sel_.points.size(), m->points.size());
            ImGui::TextUnformatted(text.c_str());
        }
        endPanel("##modelerSelection");

        struct Op {
            ModelerIcon icon;
            const char* name;
            const char* key;
            std::function<void()> run;
            bool enabled;
        };
        std::vector<Op> ops;
        const bool faces = !sel_.faces.empty(), edges = !sel_.edges.empty(), points = sel_.points.size() >= 2;
        if (mode_ == ElementMode::Face) {
            ops = {{ModelerIcon::Extrude, TR_NOOP("Extrude"), "Ctrl+E", [this] { startModal(ModalOp::Extrude); }, faces},
                   {ModelerIcon::Inset, TR_NOOP("Inset"), "I", [this] { startModal(ModalOp::Inset); }, faces},
                   {ModelerIcon::Bevel, TR_NOOP("Bevel"), "B", [this] { startModal(ModalOp::Bevel); }, faces},
                   {ModelerIcon::Subdivide, TR_NOOP("Subdivide"), nullptr, [this] { opSubdivide(); }, faces},
                   {ModelerIcon::Merge, TR_NOOP("Merge"), nullptr, [this] { opMerge(); }, sel_.faces.size() >= 2},
                   {ModelerIcon::Detach, TR_NOOP("Detach"), nullptr, [this] { opDetach(true); }, faces},
                   {ModelerIcon::Flip, TR_NOOP("Flip"), nullptr, [this] { opFlip(); }, faces},
                   {ModelerIcon::Delete, TR_NOOP("Delete"), "Del", [this] { opDelete(); }, faces}};
        } else if (mode_ == ElementMode::Edge) {
            ops = {{ModelerIcon::Extrude, TR_NOOP("Extrude"), "Ctrl+E", [this] { startModal(ModalOp::Extrude); }, edges},
                   {ModelerIcon::Bevel, TR_NOOP("Bevel"), "B", [this] { startModal(ModalOp::Bevel); }, edges},
                   {ModelerIcon::Connect, TR_NOOP("Connect"), "J", [this] { opConnect(); }, sel_.edges.size() >= 2},
                   {ModelerIcon::Bridge, TR_NOOP("Bridge"), nullptr, [this] { opBridge(); }, sel_.edges.size() == 2},
                   {ModelerIcon::Loop, TR_NOOP("Loop"), "Alt+click", [this] { opSelectLoop(false); }, edges},
                   {ModelerIcon::Ring, TR_NOOP("Ring"), nullptr, [this] { opSelectLoop(true); }, edges},
                   {ModelerIcon::Fill, TR_NOOP("Fill hole"), "F", [this] { opFill(); }, edges},
                   {ModelerIcon::Delete, TR_NOOP("Delete"), "Del", [this] { opDelete(); }, edges}};
        } else {
            ops = {{ModelerIcon::Connect, TR_NOOP("Connect"), "J", [this] { opConnect(); }, points},
                   {ModelerIcon::Weld, TR_NOOP("Weld"), nullptr, [this] { opWeld(); }, points},
                   {ModelerIcon::Collapse, TR_NOOP("Collapse"), nullptr, [this] { opCollapse(); }, points},
                   {ModelerIcon::Fill, TR_NOOP("Fill hole"), "F", [this] { opFill(); }, !sel_.points.empty()},
                   {ModelerIcon::Delete, TR_NOOP("Delete"), "Del", [this] { opDelete(); }, !sel_.points.empty()}};
        }
        // centered between the selection's panel and the tool's options; in a narrow view the buttons wrap
        const float left = view.origin.x + view.paletteWidth + g_panelSizes["##modelerSelection"].x + 16;
        const float right = std::max(left, view.origin.x + view.size.x - view.optionsWidth - 8);
        const float w = std::floor(fs * 4.2f), h = std::floor(fs * 2.9f);
        const size_t perRow = static_cast<size_t>(std::max(1.0f, std::floor((right - left - 7.0f) / (w + 3.0f))));  // (7: the panel's padding, less a gap)
        if (beginPanel("##modelerOps", ImVec2((left + right) * 0.5f, view.origin.y + 8), ImVec2(0.5f, 0))) {
            for (size_t i = 0; i < ops.size(); ++i) {
                const Op& op = ops[i];
                if (i % perRow) ImGui::SameLine();
                ImGui::PushID(static_cast<int>(i));
                ImGui::BeginDisabled(!op.enabled);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                if (ImGui::Button("##op", ImVec2(w, h))) op.run();
                ImGui::PopStyleColor();
                const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
                const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text, op.enabled ? 1.0f : 0.4f);
                ImDrawList* d = ImGui::GetWindowDrawList();
                drawModelerIcon(d, op.icon, ImVec2(p.x + w * 0.5f, p.y + h * 0.36f), fs * 1.2f, col);
                const char* name = tr(op.name);
                const ImVec2 ts = ImGui::CalcTextSize(name);
                d->PushClipRect(p, ImVec2(p.x + w, p.y + h), true);
                d->AddText(ImVec2(p.x + (w - ts.x) * 0.5f, p.y + h - ts.y - 3), col, name);
                d->PopClipRect();
                ImGui::EndDisabled();
                if (hovered) ImGui::SetTooltip("%s%s%s", tr(op.name), op.key ? "  " : "", op.key ? op.key : "");
                ImGui::PopID();
            }
        }
        endPanel("##modelerOps");
    }

    // ---- the last operation: its values can still change
    if (editing() && last_.kind != LastOp::None && last_.mesh == editAsset_ && modal_.op == ModalOp::None && !gizmoActive_) {
        if (beginPanel("##modelerLast", ImVec2(view.origin.x + view.paletteWidth + 8, view.origin.y + view.size.y - 8), ImVec2(0, 1))) {
            const char* names[] = {"", TR_NOOP("Extrude"), TR_NOOP("Extrude edges"), TR_NOOP("Inset"), TR_NOOP("Bevel"), TR_NOOP("Loop cut"),
                                   TR_NOOP("Subdivide"), TR_NOOP("Mirror"), TR_NOOP("Shape")};
            ImGui::TextDisabled("%s", tr("Last operation"));
            ImGui::TextUnformatted(tr(names[last_.kind]));
            ImGui::PushItemWidth(fs * 9);
            bool changed = false;
            switch (last_.kind) {
                case LastOp::Extrude:
                case LastOp::ExtrudeEdges:
                    changed |= ui::dragFloat(tr("Distance (m)"), &last_.amount, 0.01f, -1000.0f, 1000.0f, "%.3f");
                    if (last_.kind == LastOp::Extrude) changed |= ImGui::Checkbox(tr("Each face on its own"), &last_.individual);
                    break;
                case LastOp::Inset:
                    changed |= ui::dragFloat(tr("Amount (m)"), &last_.amount, 0.005f, 0.0f, 1000.0f, "%.3f");
                    changed |= ImGui::Checkbox(tr("Each face on its own"), &last_.individual);
                    break;
                case LastOp::Bevel: changed |= ui::dragFloat(tr("Width (m)"), &last_.amount, 0.005f, 0.001f, 1000.0f, "%.3f"); break;
                case LastOp::LoopCut:
                    changed |= ImGui::SliderFloat(tr("Position"), &last_.amount, 0.02f, 0.98f, "%.2f");
                    changed |= ImGui::SliderInt(tr("Cuts"), &last_.count, 1, 16);
                    if (last_.count > 1) ImGui::TextDisabled("%s", tr("Several cuts are spread evenly."));
                    break;
                case LastOp::Mirror: {
                    const char* axes[] = {"X", "Y", "Z"};
                    changed |= ImGui::Combo(tr("Axis"), &last_.axis, axes, 3);
                    break;
                }
                default: break;
            }
            ImGui::PopItemWidth();
            if (changed) rerunLastOp();  // while a number is dragged: one undo step when it is released
        }
        endPanel("##modelerLast");
    }

    // ---- what to do now
    const std::string hint = hintText();
    if (!hint.empty()) {
        if (beginPanel("##modelerHint", ImVec2(view.origin.x + view.size.x * 0.5f, view.origin.y + view.size.y - 10), ImVec2(0.5f, 1))) {
            ImGui::TextUnformatted(hint.c_str());
            if (isShape(tool_) && !editing()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", trf("·  grid {:.2f} m  ·  Ctrl: free", settings_.grid).c_str());
            }
        }
        endPanel("##modelerHint");
    }
}

// ============================================================================ the Modeler window

void ModelerEditor::drawWindows() {
    bool& open = context_->windowOpen("Modeler", true);
    if (focusWindow_) open = true;
    if (open) {
        // next to the Inspector the first time
        if (ImGuiWindow* inspector = ImGui::FindWindowByName("###Inspector"); inspector && inspector->DockId)
            ImGui::SetNextWindowDockID(inspector->DockId, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(360, 640), ImGuiCond_FirstUseEver);
        if (focusWindow_) ImGui::SetNextWindowFocus(), focusWindow_ = false;
        if (ImGui::Begin(windowTitle("Modeler", "Modeler").c_str(), &open)) {
        context_->undo().bindShared("scene");  // the meshes being modeled follow the scene's undo (addUndoParticipant)
        drawModelerWindow();
    }
        ImGui::End();
    }
    drawConvertDialog();
}

void ModelerEditor::drawModelerWindow() {
    if (context_->playSession()) {
        ui::emptyState(tr("Playing"), tr("The modeler works on the edited scene: stop play mode."), ui::Icon::Play);
        return;
    }
    // ---- modes
    const ElementMode modes[] = {ElementMode::Object, ElementMode::Vertex, ElementMode::Edge, ElementMode::Face};
    const ModelerIcon icons[] = {ModelerIcon::Object, ModelerIcon::Vertex, ModelerIcon::Edge, ModelerIcon::Face};
    const EntityId selected = context_->selectedEntity();
    const bool canEdit = editing() || meshOf(selected);
    const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 3) / 4.0f;
    for (int i = 0; i < 4; ++i) {
        if (i) ImGui::SameLine();
        ImGui::BeginDisabled(i > 0 && !canEdit && !modelOf(selected));
        if (iconTextButton(tr(modeName(modes[i])), icons[i], nullptr, mode_ == modes[i], w) && mode_ != modes[i]) setMode(modes[i]);
        ImGui::EndDisabled();
    }
    ImGui::Spacing();
    if (editing()) drawEditPanel();
    else drawObjectPanel();
}

void ModelerEditor::drawShapeParams(ShapeParams& s, bool live) {
    bool changed = false;
    bool done = false;  // a field finished changing (one undo step)
    auto track = [&](bool c) {
        changed |= c;
        done |= ImGui::IsItemDeactivatedAfterEdit() || (c && !ImGui::IsItemActive());
    };
    if (!ui::beginProperties("##shape")) return;
    const bool round = s.kind == ShapeKind::Cylinder || s.kind == ShapeKind::Cone || s.kind == ShapeKind::Sphere || s.kind == ShapeKind::Pipe ||
                       s.kind == ShapeKind::Torus;
    ui::propertyRow(tr("Size (m)"), tr("Width (x), height (y), depth (z). Round shapes: the diameter in x and z."));
    track(ImGui::DragFloat3("##size", &s.size.x, 0.05f, 0.01f, 10000.0f, "%.2f"));
    if (s.kind == ShapeKind::Box || s.kind == ShapeKind::Plane) {
        ui::propertyRow(tr("Segments"));
        track(ImGui::DragInt3("##seg", s.segments, 0.1f, 1, 64));
    }
    if (round || s.kind == ShapeKind::Arch) {
        ui::propertyRow(s.kind == ShapeKind::Arch ? tr("Arch segments") : tr("Sides"));
        track(ImGui::SliderInt("##sides", &s.sides, s.kind == ShapeKind::Arch ? 2 : 3, 64));
    }
    if (s.kind == ShapeKind::Sphere || s.kind == ShapeKind::Torus) {
        ui::propertyRow(tr("Rings"));
        track(ImGui::SliderInt("##rings", &s.rings, 2, 64));
    }
    if (s.kind == ShapeKind::Cylinder) {
        ui::propertyRow(tr("Height segments"));
        track(ImGui::SliderInt("##hseg", &s.segments[1], 1, 32));
    }
    if (s.kind == ShapeKind::Stairs) {
        ui::propertyRow(tr("Steps"));
        track(ImGui::SliderInt("##steps", &s.steps, 1, 64));
        ui::propertyRow(tr("Solid"), tr("Closed down to the floor; off: floating steps."));
        track(ImGui::Checkbox("##solid", &s.sideWalls));
    }
    if (s.kind == ShapeKind::Pipe || s.kind == ShapeKind::Arch || s.kind == ShapeKind::Torus) {
        ui::propertyRow(s.kind == ShapeKind::Torus ? tr("Tube radius (m)") : tr("Thickness (m)"));
        track(ui::dragFloat("##thick", &s.thickness, 0.01f, 0.01f, 100.0f, "%.2f"));
    }
    if (s.kind == ShapeKind::Door) {
        ui::propertyRow(tr("Opening (m)"), tr("Width and height of the hole."));
        track(ImGui::DragFloat2("##open", &s.opening.x, 0.05f, 0.05f, 1000.0f, "%.2f"));
        ui::propertyRow(tr("Sill (m)"), tr("0: a door; above 0: a window."));
        track(ui::dragFloat("##sill", &s.sill, 0.05f, 0.0f, 1000.0f, "%.2f"));
    }
    if (s.kind == ShapeKind::Cylinder || s.kind == ShapeKind::Cone || s.kind == ShapeKind::Pipe) {
        ui::propertyRow(tr("Closed ends"));
        track(ImGui::Checkbox("##caps", &s.caps));
    }
    ui::propertyRow(tr("Pivot"));
    int pivot = static_cast<int>(s.pivot);
    const char* pivots[] = {tr("Bottom center"), tr("Center"), tr("Corner")};
    if (ImGui::Combo("##pivot", &pivot, pivots, 3)) s.pivot = static_cast<modeler::Pivot>(pivot), changed = done = true;
    ui::propertyRow(tr("Faces inward"), tr("A room to stand in: the faces look inside."));
    track(ImGui::Checkbox("##inward", &s.inward));
    ui::endProperties();
    if (!live || !changed) return;
    const EntityId e = context_->selectedEntity();
    const AssetId id = meshOf(e);
    Doc* d = doc(id);
    if (!d || !d->mesh.shape) return;
    touch(id);
    d->mesh.shape = s;
    rebuildShape(d->mesh);
    store(id, done);
}

void ModelerEditor::drawPalette() {
    const auto& palette = grayboxPalette();
    const float size = ImGui::GetFrameHeight() * 1.25f;
    const float avail = ImGui::GetContentRegionAvail().x;
    const int perRow = std::max(1, static_cast<int>(avail / (size + ImGui::GetStyle().ItemSpacing.x + 6)));
    for (size_t i = 0; i < palette.size(); ++i) {
        if (i % static_cast<size_t>(perRow)) ImGui::SameLine();
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::BeginGroup();
        colorSwatch(palette[i].color, size);
        ImGui::EndGroup();
        if (static_cast<int>(i) == settings_.palette)
            ImGui::GetWindowDrawList()->AddRect(ImVec2(p.x - 2, p.y - 2), ImVec2(p.x + size + 2, p.y + size + 2), ui::accentColor(), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame), 2.0f);
        if (ImGui::IsItemClicked()) {
            settings_.palette = static_cast<int>(i);
            saveSettings();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(palette[i].name));
        ImGui::PopID();
    }
}

void ModelerEditor::drawObjectPanel() {
    const EntityId selected = context_->selectedEntity();
    // ---- tools: in the Scene view's palette (registerPaletteTools), their options at the view's top right
    ui::hint(tr("Draw shapes, cut openings, measure and paint with the Modeler tools of the palette on the left of the Scene view."));
    // ---- the selected objects
    const std::vector<EntityId> chosen = context_->selectedEntities();
    std::vector<EntityId> graybox;
    for (EntityId e : chosen)
        if (meshOf(e)) graybox.push_back(e);
    const AssetId selectedMesh = meshOf(selected);
    if (selectedMesh) {
        Doc* d = doc(selectedMesh);
        const AssetInfo* info = context_->assets().find(selectedMesh);
        if (d && ui::sectionHeader(tr("Selected object"), ui::Icon::Model, info ? pathToUtf8(info->path.stem()).c_str() : nullptr, true, 0, false).open) {
            ImGui::TextDisabled("%s", trf("{} faces, {} points", d->mesh.faces.size(), d->mesh.points.size()).c_str());
            if (iconTextButton(tr("Edit faces (Tab)"), ModelerIcon::Face, nullptr, false, -1)) beginEdit(selected, ElementMode::Face);
            if (d->mesh.shape) {
                ImGui::TextDisabled("%s", trf("{} - still a shape: change it here", tr(shapeName(d->mesh.shape->kind))).c_str());
                ShapeParams s = *d->mesh.shape;
                drawShapeParams(s, true);
            }
            ImGui::SeparatorText(tr("Pivot and transform"));
            if (iconTextButton(tr("Pivot: center"), ModelerIcon::Pivot)) opPivot(0);
            ImGui::SameLine();
            if (iconTextButton(tr("Pivot: bottom"), ModelerIcon::Pivot)) opPivot(1);
            ImGui::SameLine();
            if (iconTextButton(tr("Freeze"), ModelerIcon::Grid, tr("Rotation and scale of the Transform go into the mesh (the Transform is reset)."))) opReset(selected);
            ImGui::SeparatorText(tr("Mirror"));
            for (int axis = 0; axis < 3; ++axis) {
                if (axis) ImGui::SameLine();
                const char* names[] = {"X", "Y", "Z"};
                if (iconTextButton(names[axis], ModelerIcon::Mirror, tr("Adds a mirrored copy across the object's pivot, joined at the middle."))) opMirror(axis);
            }
            ImGui::SeparatorText(tr("File"));
            if (iconTextButton(tr("Export OBJ"), ModelerIcon::Export, tr("Writes Exports/<name>.obj in the project (for Blender and other tools)."))) opExportObj(selectedMesh);
            ImGui::SameLine();
            if (iconTextButton(tr("Own copy"), ModelerIcon::Detach, tr("Objects placed with the same mesh change together; this gives this one its own file."))) opMakeUnique(selected);
            // collision
            World& world = context_->editWorld();
            const ComponentId colliderId = world.registry().idOf(kColliderName);
            if (colliderId != kInvalidComponent) {
                const auto* c = static_cast<const Collider*>(world.get(colliderId, selected));
                const bool meshCollider = c && c->shape == static_cast<uint32_t>(ColliderShape::Mesh);
                if (!meshCollider && iconTextButton(tr("Collide with this shape"), ModelerIcon::Box, tr("A Mesh collider: players walk on it as it looks."))) {
                    addMeshCollider(selected);
                    context_->markSceneChanged();
                }
                if (meshCollider) ImGui::TextDisabled("%s", tr("Collides as it looks (Mesh collider)."));
            }
        }
    }
    if (graybox.size() >= 2 && ui::sectionHeader(tr("Several objects"), ui::Icon::Link, trf("{} selected", graybox.size()).c_str(), true, 0, false).open) {
        ui::hint(tr("The last selected object (the one in the Inspector) keeps the result; the others are used up."));
        if (iconTextButton(tr("Union"), ModelerIcon::Boolean, tr("One solid from all of them."))) opBoolean(BooleanOp::Union);
        ImGui::SameLine();
        if (iconTextButton(tr("Subtract"), ModelerIcon::Cut, tr("The others are cut out of it."))) opBoolean(BooleanOp::Subtract);
        ImGui::SameLine();
        if (iconTextButton(tr("Intersect"), ModelerIcon::Boolean, tr("Only what they share."))) opBoolean(BooleanOp::Intersect);
        if (iconTextButton(tr("Combine into one object"), ModelerIcon::Merge, tr("One mesh, the parts untouched (fewer objects to draw)."), false, -1)) opCombine();
    }
    if (!selectedMesh && selected != kInvalidEntity) {
        if (const AssetId model = modelOf(selected); model && context_->assets().find(model)) drawImportedPanel(model, selected);
    }
    // ---- grid
    if (ui::sectionHeader(tr("Grid and snapping"), ui::Icon::Grid, nullptr, true, 0, false).open) {
        UndoService::Ignore toolOptions;  // how the tools snap: the modeler's preferences, not the mesh
        bool changed = false;
        if (ui::beginProperties("##grid")) {
            ui::propertyRow(tr("Snap"), tr("Hold Ctrl to do the opposite."));
            changed |= ImGui::Checkbox("##snap", &settings_.snap);
            ui::propertyRow(tr("Grid (m)"));
            const float steps[] = {0.125f, 0.25f, 0.5f, 1.0f, 2.0f};
            for (size_t i = 0; i < 5; ++i) {
                if (i) ImGui::SameLine(0, 2);
                char t[16];
                std::snprintf(t, sizeof(t), "%g##g%zu", steps[i], i);
                const bool on = std::abs(settings_.grid - steps[i]) < 1e-4f;
                if (on) ImGui::PushStyleColor(ImGuiCol_Button, ui::accentColor(0.6f));
                if (ui::smallButton(t)) settings_.grid = steps[i], changed = true;
                if (on) ImGui::PopStyleColor();
            }
            ui::propertyRow(tr("Height step (m)"));
            changed |= ui::dragFloat("##height", &settings_.height, 0.01f, 0.01f, 100.0f, "%.3f");
            ui::propertyRow(tr("Rotation step (°)"));
            changed |= ui::dragFloat("##angle", &settings_.angle, 0.5f, 1.0f, 90.0f, "%.1f");
            ui::propertyRow(tr("Snap to corners"), tr("Shapes start and end on corners of other graybox objects near the mouse."));
            changed |= ImGui::Checkbox("##points", &settings_.snapToPoints);
            ui::endProperties();
        }
        if (changed) saveSettings();
    }
    // ---- colors
    if (ui::sectionHeader(tr("Graybox colors"), ui::Icon::Palette, nullptr, true, 0, false).open) {
        drawPalette();
        if (!graybox.empty() && iconTextButton(tr("Paint the selected objects"), ModelerIcon::Paint, nullptr, false, -1))
            opPaint(grayboxPalette()[static_cast<size_t>(settings_.palette)].color, settings_.material);
        ui::hint(tr("New shapes get this color; the Paint tool (G) paints single faces."));
    }
    // ---- new objects
    if (ui::sectionHeader(tr("New objects"), ui::Icon::Gear, nullptr, false, 0, false).open) {
        if (ImGui::Checkbox(tr("Give them a Mesh collider"), &settings_.collider)) saveSettings();
        ImGui::TextDisabled("%s", trf("Meshes are saved in {}", pathToUtf8(grayboxFolder().lexically_relative(context_->project().root))).c_str());
    }
    if (!history_.empty() && ui::sectionHeader(tr("History"), ui::Icon::List, nullptr, false, 0, false).open) {
        for (auto it = history_.rbegin(); it != history_.rend() && it - history_.rbegin() < 12; ++it) ImGui::BulletText("%s", tr(it->c_str()));
        ui::hint(tr("Ctrl+Z / Ctrl+Y undo and redo modeling like every other change."));
    }
}

void ModelerEditor::drawImportedPanel(AssetId model, EntityId e) {
    const AssetInfo* info = context_->assets().find(model);
    if (!info || !ui::sectionHeader(tr("Imported model"), ui::Icon::Model, pathToUtf8(info->path.filename()).c_str(), true, 0, false).open) return;
    ui::hint(tr("A model from a file is read-only. The modeler can make an editable copy of it (the file stays as it is)."));
    if (iconTextButton(tr("Edit a copy in the modeler..."), ModelerIcon::Box, nullptr, false, -1)) openConvert(model, e);
}

void ModelerEditor::drawConvertDialog() {
    if (convert_.open) {
        ImGui::OpenPopup("###modelerConvert");
        convert_.open = false;
        convert_.analyzed = false;
    }
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 30, 0), ImGuiCond_Appearing);
    const std::string title = std::string(tr("Edit an imported model")) + "###modelerConvert";
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
    const AssetInfo* info = context_->assets().find(convert_.source);
    if (!info) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    ImGui::TextUnformatted(pathToUtf8(info->path.filename()).c_str());
    if (convert_.skinned) {
        ui::helpBox(tr("This model has a skeleton: its points follow bones, so it cannot be edited as a mesh."), 2);
        if (ui::button(tr("Close"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    ui::hint(tr("The modeler makes an editable copy (.polymesh) next to the model file. The model file stays as it is; the object in the scene switches to the copy."));
    bool changed = false;
    UndoService::Ignore conversionOptions;  // options of the conversion below (the conversion itself is an undo step)
    ImGui::SeparatorText(tr("Preparing the mesh"));
    if (ui::beginProperties("##conv")) {
        ui::propertyRow(tr("Weld points closer than (m)"), tr("Importers split points at UV and normal seams; the modeler joins them again."));
        changed |= ui::dragFloat("##weld", &convert_.options.weldDistance, 0.0001f, 0.0f, 1.0f, "%.4f");
        ui::propertyRow(tr("Triangles into polygons"), tr("Neighbor triangles of one plane become quads and polygons: much easier to edit."));
        changed |= ImGui::Checkbox("##merge", &convert_.options.mergeCoplanar);
        if (convert_.options.mergeCoplanar) {
            ui::propertyRow(tr("Same plane within (°)"));
            changed |= ui::dragFloat("##angle", &convert_.options.coplanarDegrees, 0.1f, 0.0f, 45.0f, "%.1f");
        }
        ui::propertyRow(tr("Keep UVs"));
        changed |= ImGui::Checkbox("##uv", &convert_.options.keepUvs);
        ui::propertyRow(tr("Keep colors"));
        changed |= ImGui::Checkbox("##colors", &convert_.options.keepColors);
        ui::propertyRow(tr("Smooth shading"), tr("Round models: one smoothing group for every face."));
        changed |= ImGui::Checkbox("##smooth", &convert_.options.smoothNormals);
        ui::endProperties();
    }
    if (changed || !convert_.analyzed) {
        convert_.analyzed = true;
        convert_.report = {};
        MeshData mesh;
        if (readMesh(context_->assets().importedPath(convert_.source, ".mesh"), mesh)) {
            if (mesh.indices.size() / 3 <= 200000) fromMeshData(mesh, convert_.options, &convert_.report);
            else convert_.report.triangles = mesh.indices.size() / 3;
        }
    }
    ImGui::SeparatorText(tr("What it becomes"));
    const auto& r = convert_.report;
    ImGui::TextUnformatted(trf("{} triangles -> {} faces, {} points", r.triangles, r.faces, r.points).c_str());
    if (r.welded) ImGui::TextDisabled("%s", trf("{} doubled points joined", r.welded).c_str());
    if (r.boundaryEdges) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", trf("{} open edges (holes): Fill hole closes them", r.boundaryEdges).c_str());
    if (r.nonManifoldEdges) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", trf("{} edges shared by more than two faces: some operations skip them", r.nonManifoldEdges).c_str());
    if (r.triangles > 20000) ui::helpBox(tr("A big mesh: editing works, but the modeler is made for graybox-sized meshes."), 1);
    ImGui::Spacing();
    if (ui::button(tr("Cancel"))) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ui::accentColor(0.75f));
    if (ui::button(tr("Make the copy and edit it"))) {
        std::string error;
        modeler::ConvertReport report;
        const AssetId id = convertModel(convert_.source, convert_.options, &report, &error);
        if (!id) {
            logError("{}", trf("Could not make an editable copy: {}", error));
        } else {
            World& world = context_->editWorld();
            const EntityId e = convert_.entity;
            if (e != kInvalidEntity && world.alive(e)) {
                const ComponentId modelId = world.registry().idOf(kModelName);
                if (auto* model = static_cast<Model*>(world.get(modelId, e))) {
                    const AssetId old = model->mesh;
                    model->mesh = id;
                    const ComponentId colliderId = world.registry().idOf(kColliderName);
                    if (colliderId != kInvalidComponent)
                        if (auto* c = static_cast<Collider*>(world.get(colliderId, e)); c && c->mesh == old) c->mesh = 0;
                }
                context_->markSceneChanged();
                beginEdit(e, ElementMode::Face);
            } else if (const AssetInfo* made = context_->assets().find(id)) {
                context_->selectFile(made->path);
            }
            logInfo("{}", trf("Editable copy made: {} faces from {} triangles", report.faces, report.triangles));
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor();
    ImGui::EndPopup();
}

void ModelerEditor::drawEditPanel() {
    PolyMesh* m = editMesh();
    if (!m) return;
    const AssetInfo* info = context_->assets().find(editAsset_);
    // ---- what is being edited
    ImGui::TextUnformatted(info ? pathToUtf8(info->path.stem()).c_str() : "?");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", trf("{} faces, {} points", m->faces.size(), m->points.size()).c_str());
    if (iconTextButton(tr("Done (Tab)"), ModelerIcon::Object, nullptr, false, -1)) {
        endEdit();
        return;
    }
    // ---- selection
    if (ui::sectionHeader(tr("Selection"), ui::Icon::Filter, nullptr, true, 0, false).open) {
        if (iconTextButton(tr("All"), ModelerIcon::Marquee, "Ctrl+A")) opSelectAll();
        ImGui::SameLine();
        if (iconTextButton(tr("Grow"), ModelerIcon::Grow, "Ctrl++")) opGrow(true);
        ImGui::SameLine();
        if (iconTextButton(tr("Shrink"), ModelerIcon::Shrink, "Ctrl+-")) opGrow(false);
        if (mode_ == ElementMode::Edge) {
            if (iconTextButton(tr("Loop"), ModelerIcon::Loop, tr("Alt+click an edge"))) opSelectLoop(false);
            ImGui::SameLine();
            if (iconTextButton(tr("Ring"), ModelerIcon::Ring, tr("Ctrl+Alt+click an edge"))) opSelectLoop(true);
        }
        if (mode_ == ElementMode::Face) {
            if (iconTextButton(tr("Similar"), ModelerIcon::Similar, tr("Faces of the same color facing the same way."))) opSelectSimilar();
            ImGui::SameLine();
            if (iconTextButton(tr("Whole piece"), ModelerIcon::Object, tr("Double-click a face."))) {
                sel_.faces = connectedFaces(*m, sel_.faces);
            }
        }
        if (ImGui::Checkbox(tr("See through (X-ray)"), &settings_.xray)) saveSettings();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Pick and show points, edges and faces behind others too."));
    }
    // ---- operations
    if (ui::sectionHeader(tr("Operations"), ui::Icon::Tool, tr(modeName(mode_)), true, 0, false).open) {
        struct Op {
            ModelerIcon icon;
            const char* name;
            const char* tip;
            std::function<void()> run;
            bool enabled;
        };
        const bool faces = !sel_.faces.empty(), edges = !sel_.edges.empty();
        std::vector<Op> ops;
        if (mode_ == ElementMode::Face)
            ops = {{ModelerIcon::Extrude, TR_NOOP("Extrude"), TR_NOOP("Ctrl+E, or Shift+drag the gizmo"), [this] { startModal(ModalOp::Extrude); }, faces},
                   {ModelerIcon::Inset, TR_NOOP("Inset"), "I", [this] { startModal(ModalOp::Inset); }, faces},
                   {ModelerIcon::Bevel, TR_NOOP("Bevel"), "B", [this] { startModal(ModalOp::Bevel); }, faces},
                   {ModelerIcon::Subdivide, TR_NOOP("Subdivide"), nullptr, [this] { opSubdivide(); }, faces},
                   {ModelerIcon::Triangulate, TR_NOOP("Triangulate"), nullptr, [this] { opTriangulate(); }, faces},
                   {ModelerIcon::Merge, TR_NOOP("Merge"), TR_NOOP("Neighbor faces into one"), [this] { opMerge(); }, sel_.faces.size() >= 2},
                   {ModelerIcon::Flip, TR_NOOP("Flip"), TR_NOOP("Turn faces inside out (all of them when none is selected)"), [this] { opFlip(); }, true},
                   {ModelerIcon::Detach, TR_NOOP("Split off"), TR_NOOP("The faces stop sharing points with the rest"), [this] { opDetach(false); }, faces},
                   {ModelerIcon::Detach, TR_NOOP("To object"), TR_NOOP("The faces become a new object"), [this] { opDetach(true); }, faces},
                   {ModelerIcon::Delete, TR_NOOP("Delete"), "Del / X", [this] { opDelete(); }, faces}};
        else if (mode_ == ElementMode::Edge)
            ops = {{ModelerIcon::Extrude, TR_NOOP("Extrude"), TR_NOOP("Open edges only (Ctrl+E)"), [this] { startModal(ModalOp::Extrude); }, edges},
                   {ModelerIcon::Bevel, TR_NOOP("Bevel"), "B", [this] { startModal(ModalOp::Bevel); }, edges},
                   {ModelerIcon::Connect, TR_NOOP("Connect"), TR_NOOP("A new edge between the middles of edges of one face (J)"), [this] { opConnect(); }, sel_.edges.size() >= 2},
                   {ModelerIcon::Bridge, TR_NOOP("Bridge"), TR_NOOP("A face between two open edges"), [this] { opBridge(); }, sel_.edges.size() == 2},
                   {ModelerIcon::Weld, TR_NOOP("Dissolve"), TR_NOOP("Remove the edges, joining their faces"), [this] { opDissolve(); }, edges},
                   {ModelerIcon::Fill, TR_NOOP("Fill hole"), "F", [this] { opFill(); }, edges},
                   {ModelerIcon::Delete, TR_NOOP("Delete"), TR_NOOP("The faces using the edges (Del / X)"), [this] { opDelete(); }, edges}};
        else
            ops = {{ModelerIcon::Connect, TR_NOOP("Connect"), TR_NOOP("Split faces between the points (J)"), [this] { opConnect(); }, sel_.points.size() >= 2},
                   {ModelerIcon::Weld, TR_NOOP("Weld"), TR_NOOP("Join points closer than a quarter of the grid"), [this] { opWeld(); }, sel_.points.size() >= 2},
                   {ModelerIcon::Collapse, TR_NOOP("Collapse"), TR_NOOP("All points into one, at their center"), [this] { opCollapse(); }, sel_.points.size() >= 2},
                   {ModelerIcon::Fill, TR_NOOP("Fill hole"), "F", [this] { opFill(); }, !sel_.points.empty()},
                   {ModelerIcon::Delete, TR_NOOP("Delete"), TR_NOOP("The faces using the points (Del / X)"), [this] { opDelete(); }, !sel_.points.empty()}};
        const float avail = ImGui::GetContentRegionAvail().x;
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const int cols = avail > ImGui::GetFontSize() * 18 ? 3 : 2;
        const float w = (avail - spacing * (cols - 1)) / cols;
        for (size_t i = 0; i < ops.size(); ++i) {
            if (i % cols) ImGui::SameLine();
            ImGui::BeginDisabled(!ops[i].enabled);
            ImGui::PushID(static_cast<int>(i));
            const std::string tip = ops[i].tip ? tr(ops[i].tip) : std::string();
            if (iconTextButton(tr(ops[i].name), ops[i].icon, tip.empty() ? nullptr : tip.c_str(), false, w)) ops[i].run();
            ImGui::PopID();
            ImGui::EndDisabled();
        }
        ImGui::Spacing();
        if (iconTextButton(tr("Knife (K)"), ModelerIcon::Knife, nullptr, tool_ == Tool::Knife)) tool_ = tool_ == Tool::Knife ? Tool::Select : Tool::Knife, knife_ = {};
        ImGui::SameLine();
        ImGui::BeginDisabled(mode_ == ElementMode::Vertex);
        if (iconTextButton(tr("Loop cut (L)"), ModelerIcon::LoopCut, nullptr, tool_ == Tool::LoopCut)) tool_ = tool_ == Tool::LoopCut ? Tool::Select : Tool::LoopCut;
        ImGui::EndDisabled();
    }
    // ---- look of faces
    if (ui::sectionHeader(tr("Color and UVs"), ui::Icon::Palette, nullptr, true, 0, false).open) {
        drawPalette();
        ImGui::BeginDisabled(sel_.faces.empty());
        if (iconTextButton(tr("Paint the selected faces"), ModelerIcon::Paint, nullptr, false, -1))
            opPaint(grayboxPalette()[static_cast<size_t>(settings_.palette)].color, settings_.material);
        ImGui::EndDisabled();
        static int uvMode = 0;
        static float uvScale = 1.0f, uvRotation = 0.0f;
        if (!sel_.faces.empty()) {
            const Face& f = m->faces[*sel_.faces.begin()];
            if (!ImGui::IsAnyItemActive()) uvMode = static_cast<int>(f.uvMode), uvScale = f.uvScale, uvRotation = f.uvRotation;
        }
        if (ui::beginProperties("##uv")) {
            ui::propertyRow(tr("Projection"), tr("World: meters along the axes the face looks at (textures never stretch). Planar: in the face's own plane. Manual: the UVs of an imported model."));
            const char* modes[] = {tr("World"), tr("Planar"), tr("Manual")};
            const bool a = ImGui::Combo("##mode", &uvMode, modes, 3);
            ui::propertyRow(tr("Meters per repeat"));
            const bool b = ui::dragFloat("##scale", &uvScale, 0.01f, 0.001f, 1000.0f, "%.3f");
            const bool bDone = ImGui::IsItemDeactivatedAfterEdit();
            ui::propertyRow(tr("Rotation (°)"));
            const bool c = ui::dragFloat("##rot", &uvRotation, 1.0f, -360.0f, 360.0f, "%.0f");
            const bool cDone = ImGui::IsItemDeactivatedAfterEdit();
            ui::endProperties();
            if (a || (b && bDone) || (c && cDone)) opUv(static_cast<UvMode>(uvMode), uvScale, uvRotation);
        }
        bool smooth = !sel_.faces.empty() && m->faces[*sel_.faces.begin()].smooth != 0;
        ImGui::BeginDisabled(sel_.faces.empty());
        if (ImGui::Checkbox(tr("Smooth shading"), &smooth)) {
            const auto faces = sel_.faces;
            apply("Smooth shading", [&](PolyMesh& mesh) {
                for (uint32_t f : faces) mesh.faces[f].smooth = smooth ? 1u : 0u;
                Selection s;
                s.faces = faces;
                return s;
            });
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Round parts: the selected faces share their normals."));
    }
    // ---- pivot, mirror
    if (ui::sectionHeader(tr("Pivot and mirror"), ui::Icon::Move, nullptr, false, 0, false).open) {
        if (iconTextButton(tr("Pivot to selection"), ModelerIcon::Pivot)) opPivot(0);
        ImGui::SameLine();
        if (iconTextButton(tr("Pivot to bottom"), ModelerIcon::Pivot)) opPivot(1);
        for (int axis = 0; axis < 3; ++axis) {
            if (axis) ImGui::SameLine();
            const char* names[] = {"Mirror X", "Mirror Y", "Mirror Z"};
            if (iconTextButton(tr(names[axis]), ModelerIcon::Mirror)) opMirror(axis);
        }
    }
    if (!history_.empty() && ui::sectionHeader(tr("History"), ui::Icon::List, nullptr, false, 0, false).open) {
        for (auto it = history_.rbegin(); it != history_.rend() && it - history_.rbegin() < 12; ++it) ImGui::BulletText("%s", tr(it->c_str()));
        ui::hint(tr("Ctrl+Z / Ctrl+Y undo and redo modeling like every other change."));
    }
    ui::hint(tr("Gizmo: W move, E rotate, R scale. Shift+drag: extrude. 1 / 2 / 3: points, edges, faces. Tab: done."));
}

}  // namespace me::editor

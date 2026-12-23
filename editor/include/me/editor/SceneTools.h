#pragma once
// The Scene view's tool palette: one place where every interactive scene tool is picked, the
// editor's own (Move, Rotate, Scale) and those of packages (terrain brushes, splines, the modeler).
//
// A package adds its tools in EditorPackage::registerPaletteTools() (they are removed when the
// package is switched off). The editor draws them as a vertical strip on the left of the Scene view,
// in groups, and shows the options of the active tool in one panel at the top right of the view.
//
// Exactly one tool is active. The default is the editor's transform tool last used (Move at
// first): Esc (unless the tool used it, SceneToolInput::escapeHandled) and Q go back to it, and so
// does the palette when the active tool stops being available. Only the active tool gets its
// `scene` call, so tools no longer have to decide among themselves who owns the mouse; the entity
// gizmo is drawn only while a transform tool is active.
//
// EditorPackage::sceneTool() is still called every frame for every package: it is for what picks one of
// the package's tools, i.e. keys, and a click on a handle that is shown while a transform tool is active
// (a NavLink's end, a joint of the clip being edited: SceneToolInput::transformToolActive()).
#include <functional>
#include <string>

#include <imgui.h>

#include "me/editor/EditorUi.h"

namespace me::editor {

struct SceneToolInput;

// Texts are English: the editor translates them when it draws them, in the domain of the package that added the tool
// (packages/<id>/locales, see me/editor/I18n.h), so they follow a change of language.
struct PaletteTool {
    std::string id;       // unique: "<package>.<tool>", e.g. "me.terrain.sculpt"
    std::string group;    // the group's title: "Terrain". Tools with the same group sit together
    std::string label;    // "Sculpt"
    std::string tooltip;  // "Shape the ground with brushes": under the label in the tooltip
    std::string shortcut; // shown in the tooltip: "B", "Tab" (not translated)
    // Pressed in the Scene view (no Ctrl / Alt, the active tool not capturing the keyboard): activates the tool.
    // ImGuiKey_None: the package handles the keys itself (e.g. several keys that pick a shape) and calls activate().
    ImGuiKey key = ImGuiKey_None;
    ui::Icon icon = ui::Icon::Tool;
    // Draws the icon instead of `icon` (a package's own icons, e.g. the modeler's), centered, `size` pixels wide.
    std::function<void(ImDrawList* draw, ImVec2 center, float size, ImU32 color)> drawIcon;
    // Whether the tool can be used now (e.g. terrain brushes: a terrain exists). Null: always. Asked every frame:
    // keep it cheap. An unavailable tool is greyed out; a group with no available tool shrinks to one button.
    std::function<bool()> available;
    std::string unavailableHint;  // tooltip of the greyed out tool: "Select a road or a river"
    // Called when the tool becomes active / stops being active (another tool was picked, Esc, it became
    // unavailable, play mode started). Make them idempotent: a package that syncs its own state with
    // the palette may already be there.
    std::function<void()> activate, deactivate;
    // Every frame while active, after the overlays and before the gizmo and click-to-select (see SceneToolInput).
    std::function<void(SceneToolInput& view)> scene;
    // The tool's options, drawn in the options panel of the Scene view (ImGui widgets, the panel's width).
    // Null: the panel is not shown for this tool.
    std::function<void()> options;
};

class ScenePalette {
public:
    virtual ~ScenePalette() = default;
    // Adds a tool (a tool with the same id is replaced). From registerPaletteTools() or later.
    virtual void add(PaletteTool tool) = 0;
    virtual void remove(const std::string& id) = 0;
    // Makes a tool active (the previous one is deactivated first). False: no such tool, or it is not available.
    // Calling it for the active tool does nothing. Called from a tool's own callback it takes effect right after it.
    virtual bool activate(const std::string& id) = 0;
    // Back to the default tool (the transform tool last used).
    virtual void activateDefault() = 0;
    virtual const std::string& active() const = 0;
    bool isActive(const std::string& id) const { return active() == id; }
};

}  // namespace me::editor

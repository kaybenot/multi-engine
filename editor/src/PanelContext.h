#pragma once
// What a panel of the editor gets instead of EditorApp (docs/design/architecture-audit.md, stage 6: panels as
// classes of their own): the services that own the editor's state, and the few things a panel asks the editor
// to do. A panel keeps its own state (filters, scroll, history) and draws one window.
//
// Every window of the editor is one: AI Assistants, Build Settings, Console, Events, Game (GameViewPanel.h), Hierarchy,
// History, Input Actions, Inspector, Instances, Maps, Network, Package Manager, Play settings, Preferences, Prefs, Project
// (ContentBrowserPanel.h), Project Layout, Project Settings, Scene (SceneViewPanel.h). What several panels ask for is
// here; what only one needs is its own Host (setHost, as SceneService has).
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace me {
struct ComponentDesc;
struct Project;
}

namespace me::editor {

class EditorContext;
class EditorPackage;
class SelectionService;
class SceneEditing;
class SceneService;
class MapService;
class PlayService;
class BuildService;
class AgentService;
struct EditorSettings;
struct EditorOptions;

struct PanelContext {
    // What packages get too (me/editor/EditorContext.h): windows (windowOpen, focusWindow), the open project with its
    // settings and assets, the renderer, the tools, building the scripts. After a change to projectSettings():
    // saveProjectSettings() (their undo history is the shared "projectSettings", UndoService::bindShared).
    EditorContext& editor;
    SelectionService& selection;
    SceneService& scenes;
    SceneEditing& editing;  // the selected entities: delete, duplicate, folders; asking for the camera or a rename
    MapService& maps;
    PlayService& play;
    BuildService& build;
    AgentService& agent;
    EditorSettings& settings;      // the user's preferences; after a change: editor.saveEditorSettings()
    const EditorOptions& options;  // how the editor was started: the engine's folders, the background mode
    // ---- what the editor does for a panel
    std::function<const Project*()> project = {};  // the open project (null on the start screen)
    // A text file in the code editor (or the external one), at a line / column (1-based; 0: the start).
    std::function<void(const std::filesystem::path& file, int line, int column)> openScript = {};
    // The Inspector's fields for a component or an event's values. True: changed.
    std::function<bool(const ComponentDesc& desc, uint8_t* data, bool readOnly)> componentFields = {};
    // Seconds since the editor started: the shader Time node outside of play mode.
    std::function<double()> time = {};
    // The Project Settings window at one of its pages ("Player", "Network", ...).
    std::function<void(const std::string& page)> showProjectSettings = {};
    // fn(package) for every working editor package; one that throws is switched off (EditorApp::forEachPackage).
    std::function<void(const char* what, const std::function<void(EditorPackage&)>& fn)> forEachPackage = {};
    // C# [ToolbarItem("Scene" | "Game" | "Hierarchy" | "Project")] methods, drawn in the window's toolbar.
    std::function<void(const char* toolbar)> toolbarItems = {};
};

// A window of the editor drawn by a class of its own. draw() is the whole window: Begin ... End.
class Panel {
public:
    explicit Panel(PanelContext& context) : context_(context) {}
    virtual ~Panel() = default;
    Panel(const Panel&) = delete;
    Panel& operator=(const Panel&) = delete;
    virtual void draw() = 0;

protected:
    PanelContext& context_;
};

}  // namespace me::editor

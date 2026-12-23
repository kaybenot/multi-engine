#pragma once
// What a panel of the editor gets instead of EditorApp (docs/design/architecture-audit.md, stage 6: panels as
// classes of their own): the services that own the editor's state, and the few things a panel asks the editor
// to do. A panel keeps its own state (filters, scroll, history) and draws one window.
//
// Panels moved so far: Console (ConsolePanel.h), Events (EventsPanel.h), History (HistoryPanel.h), Input Actions
// (InputActionsPanel.h), Instances (InstancesPanel.h), Network (NetworkPanel.h), Prefs (PrefsPanel.h). The others are still methods of
// EditorApp; each that moves adds here only what it needs and no service provides.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace me {
struct ComponentDesc;
struct Project;
struct ProjectSettings;
}

namespace me::editor {

class SelectionService;
class SceneService;
class PlayService;
class BuildService;
class AgentService;

struct PanelContext {
    SelectionService& selection;
    SceneService& scenes;
    PlayService& play;
    BuildService& build;
    AgentService& agent;
    // ---- what the editor does for a panel
    std::function<const Project*()> project;  // the open project (null on the start screen)
    // The open / closed flag of a window, remembered across sessions (EditorContext::windowOpen): a window's close box.
    std::function<bool&(const std::string& id)> windowOpen;
    // A text file in the code editor (or the external one), at a line / column (1-based; 0: the start).
    std::function<void(const std::filesystem::path& file, int line, int column)> openScript;
    // The open project's settings, and writing them after a change (running play mode gets them at once). Their undo
    // history is the shared "projectSettings" (UndoService::bindShared).
    std::function<ProjectSettings&()> projectSettings;
    std::function<void()> saveProjectSettings;
    // The Inspector's fields for a component or an event's values. True: changed.
    std::function<bool(const ComponentDesc& desc, uint8_t* data, bool readOnly)> componentFields;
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

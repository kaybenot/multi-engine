#pragma once
// Editor part of an engine module (see me/modules/Module.h). It lives as long as its module is
// enabled in the open project and plugs into the editor through these hooks: menu items,
// windows, inspector widgets, scene-view drawing, project settings pages, asset importers.
//
// Everything a module may need from the editor is in EditorContext (EditorContext.h).
// Hooks are called on the main thread, inside the ImGui frame where it makes sense. An
// exception thrown by a hook is caught by the editor: the module is switched off for the rest
// of the session and the error is shown in the console (the editor keeps running).
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "me/assets/AssetDatabase.h"
#include "me/core/Types.h"
#include "me/render/Math.h"
#include "me/world/ComponentRegistry.h"

namespace me {
class World;
struct ProjectSettings;
}  // namespace me

namespace me::editor {

class EditorContext;

// Menus modules can add items to (Unity-style menu bar), plus the scene view's Gizmos menu.
enum class Menu { File, Edit, Assets, Entity, Component, Window, Tools, Help, Gizmos };

// What happened, for modules that keep their own state in sync.
enum class EditorEvent {
    FilesChanged,    // files changed on disk (focus regained, build finished, git pull, ...)
    ScriptsBuilt,
    GameBuilt,
    SceneOpened,
    SceneSaved,
};

// The scene view, for drawing in world space (wireframes, labels, icons).
struct SceneOverlay {
    ImDrawList* draw = nullptr;
    render::Mat4 viewProj;
    ImVec2 origin;  // screen position of the view's top-left corner
    ImVec2 size;
    World* world = nullptr;            // what the view shows (edit world or a play world)
    EntityId selected = kInvalidEntity;
    bool playing = false;
    // World position -> screen position. False when behind the camera.
    bool project(Vec3 p, ImVec2& out) const {
        float sx, sy, depth;
        if (!render::projectToScreen(viewProj, p, sx, sy, depth)) return false;
        out = ImVec2(origin.x + sx * size.x, origin.y + sy * size.y);
        return true;
    }
};

// How the inspector shows one field of a component (customizeField()).
struct FieldWidget {
    enum class Kind { Default, Hidden, Enum, Checkbox, Degrees, Color } kind = Kind::Default;
    std::vector<const char*> options;  // Enum: names (English, translated by the editor) for 0, 1, 2, ...
    const char* tooltip = nullptr;     // English
};

class EditorModule {
public:
    virtual ~EditorModule() = default;

    // Called right after creation (a project is open) and right before destruction.
    virtual void attach(EditorContext& context) { context_ = &context; }
    virtual void detach() {}

    virtual void update(float /*dt*/) {}  // every frame, before the UI
    virtual void onEvent(EditorEvent /*event*/) {}
    virtual void onPlayStarted() {}
    virtual void onPlayStopped() {}
    virtual void onProjectSettingsChanged() {}

    // ---- UI
    virtual void drawMenu(Menu /*menu*/) {}  // inside that menu: add MenuItems
    virtual void drawWindows() {}            // the module's own windows
    // Status bar text (right side of the menu bar), e.g. the git branch. Empty = nothing.
    virtual std::string statusText() const { return {}; }

    // ---- inspector
    // Custom widget for a field of a component (return true if `out` was filled).
    virtual bool customizeField(const ComponentDesc& /*component*/, const FieldDesc& /*field*/, const uint8_t* /*data*/,
                                FieldWidget& /*out*/) {
        return false;
    }
    // Extra UI below a component's fields (buttons, warnings). Returns true if it changed the entity.
    virtual bool drawComponentExtras(World& /*world*/, EntityId /*entity*/, const ComponentDesc& /*component*/) { return false; }
    // Inspector for a selected file the module owns (e.g. a model's import settings). Return true if handled.
    virtual bool drawAssetInspector(const AssetInfo& /*asset*/) { return false; }
    // A badge next to a file in the content browser (e.g. git status). 0 = none.
    virtual char fileBadge(const std::filesystem::path& /*file*/, ImU32& /*color*/, const char*& /*tooltip*/) const { return 0; }

    // ---- scene view
    virtual void drawSceneOverlay(const SceneOverlay& /*view*/) {}

    // ---- project settings (Edit > Project Settings): pages with English names
    virtual std::vector<std::string> settingsPages() const { return {}; }
    // Returns true if a setting changed (the editor saves and applies it).
    virtual bool drawSettingsPage(const std::string& /*page*/, ProjectSettings& /*settings*/) { return false; }

    // ---- assets: importers turn source files into what the game loads (e.g. models -> .mesh)
    virtual bool importsFile(const std::filesystem::path& /*file*/) const { return false; }
    // Imports what is outdated (force = everything it owns). Returns the ids that changed.
    virtual std::vector<AssetId> importAssets(AssetDatabase& /*assets*/, bool /*force*/) { return {}; }

protected:
    EditorContext* context_ = nullptr;
};

using EditorModuleFactory = std::unique_ptr<EditorModule> (*)();

// Editor parts of all modules compiled into the editor (filled by the generated list).
class EditorModuleCatalog {
public:
    struct Entry {
        std::string id;  // module id from module.json
        EditorModuleFactory create = nullptr;
    };
    static EditorModuleCatalog& instance();
    void add(std::string id, EditorModuleFactory create) { entries_.push_back({std::move(id), create}); }
    const std::vector<Entry>& entries() const { return entries_; }
    const Entry* find(std::string_view id) const {
        for (const Entry& e : entries_)
            if (e.id == id) return &e;
        return nullptr;
    }

private:
    std::vector<Entry> entries_;
};

void registerEditorModules(EditorModuleCatalog& catalog);  // generated

}  // namespace me::editor

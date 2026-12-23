#pragma once
// The editor's ScenePalette (me/editor/SceneTools.h): the tools of the Scene view with their owner (the
// editor or a package), the active one, the strip on the left of the view, the options panel and the keys.
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "me/editor/EditorPackage.h"
#include "me/editor/SceneTools.h"

namespace me::editor {

class EditorScenePalette final : public ScenePalette {
public:
    // Runs a callback of a tool so that an error in it does not take the editor down (EditorApp::guard). False: it failed;
    // the owner's tools are removed and `faulted` is told (the editor switches the package off).
    using Guard = std::function<bool(const char* what, const std::function<void()>& fn)>;
    void setGuard(Guard guard) { guard_ = std::move(guard); }
    void setFaulted(std::function<void(const std::string& owner)> faulted) { faulted_ = std::move(faulted); }

    // Tools added from now on belong to `owner` (a package id; "editor" by default).
    void setOwner(std::string owner) { owner_ = std::move(owner); }
    // Removes every tool of `owner` (package switched off). `deactivate`: its active tool is told first (false
    // when the package failed: no more calls into it).
    void removeOwner(const std::string& owner, bool deactivate = true);
    // The tool Esc / Q and an unavailable tool go back to (the editor's transform tool last used).
    void setDefault(std::string id) { default_ = std::move(id); }
    const std::string& defaultTool() const { return default_; }
    // The active tool is one of the editor's (Move, Rotate, Scale): the entity gizmo is drawn.
    bool editorToolActive() const;

    // Once per frame before the Scene view: an active tool that is no longer available gives way to the default.
    void update();
    // Draws the strip of tools on the left of the view and the active tool's options at its top right; returns the
    // strip's width. Inside the Scene window, after the scene image.
    float draw(ImVec2 origin, ImVec2 size);
    // The width the options panel took on the right in the last draw() (0: the active tool has no options).
    float optionsWidth() const { return optionsWidth_; }
    // The active tool's `scene` call.
    void runScene(SceneToolInput& view);
    // Tool keys, Esc and Q (the view has the keyboard, nothing is typed, the camera is not flying). After runScene().
    void keys(const SceneToolInput& view);

    // ---- ScenePalette
    void add(PaletteTool tool) override;
    void remove(const std::string& id) override;
    bool activate(const std::string& id) override;
    void activateDefault() override;
    const std::string& active() const override { return active_; }

private:
    struct Entry {
        std::shared_ptr<PaletteTool> tool;
        std::string owner;
    };
    Entry* find(const std::string& id);
    bool available(const Entry& e);
    // Calls a callback of a tool (guarded); a failure removes its owner's tools after the call.
    void call(const Entry& e, const char* what, const std::function<void()>& fn);
    void switchTo(const std::string& id);
    void finishCalls();  // pending switches and faults, after the last callback returned
    void drawOptions(Entry& e, ImVec2 origin, ImVec2 size);
    float optionsWidth_ = 0.0f;

    std::vector<Entry> tools_;
    std::string owner_ = "editor";
    std::string active_, default_;
    std::string pending_;
    bool hasPending_ = false;
    int inCallback_ = 0;
    std::vector<std::string> faultedOwners_;
    Guard guard_;
    std::function<void(const std::string&)> faulted_;
    std::vector<std::string> collapsedOptions_;  // tools whose options panel the user folded
};

}  // namespace me::editor

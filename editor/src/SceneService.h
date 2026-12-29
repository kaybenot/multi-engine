#pragma once
// The scene being edited as a document (docs/design/architecture-audit.md, stage 6: the services of EditorApp).
//
// EditScene is the model: the world, the entities' editor data and the undo steps. This service is what happens to
// it as a file: new, open, reload, save, the question before unsaved changes are lost, and the recovery copy kept
// in Library/Recovery while the scene has unsaved changes (offered back after a crash).
//
// It draws nothing: when a dialog is needed it asks the host (Prompt), and the dialog calls back
// (continueAfterSave, restoreRecovery, ...).
#include <filesystem>
#include <functional>
#include <string>

#include "EditScene.h"

namespace me {
struct Project;
}

namespace me::editor {

class SelectionService;

class SceneService {
public:
    // A dialog of the editor the service needs.
    enum class Prompt {
        SaveAs,    // the scene has no file yet: ask for a name (then EditScene::saveFile and continueAfterSave)
        Unsaved,   // save / don't save / cancel before the pending action runs
        Recovery,  // a recovery copy was found: restore or discard
    };
    // What the service needs from the editor around it.
    struct Host {
        std::function<const Project*()> project;  // the open project (null on the start screen)
        std::function<bool()> playing;            // play mode runs: no reload, no recovery copies
        std::function<int()> autosaveSeconds;     // Preferences: how often the recovery copy is written (<= 0: never)
        std::function<void()> opened;             // a scene file was opened (packages hear SceneOpened)
        std::function<void()> saved;              // the scene was written to its file (assets, maps, packages)
        std::function<void(Prompt)> ask;
    };

    explicit SceneService(SelectionService& selection) : selection_(selection) {}
    void setHost(Host host) { host_ = std::move(host); }

    EditScene& scene() { return edit_; }
    const EditScene& scene() const { return edit_; }

    // "Untitled", "Forest (cells)": the scene's name in titles.
    std::string displayName() const;

    void newScene();
    bool open(const std::filesystem::path& file);
    // The open scene again from its file (it changed on disk); the selected entity stays when it still exists.
    bool reload();
    // Writes the scene to its file. Without a file it asks for a name (Prompt::SaveAs) and returns false.
    bool save();

    // Runs `action` now, or after the user answered the unsaved-changes dialog (never, when they cancel).
    void runOrAskToSave(std::function<void()> action);
    void continueAfterSave();  // the dialogs: the scene was saved, or its changes are not wanted
    void cancelAfterSave();
    void discardChanges();     // "Don't save": nothing is unsaved any more

    // ---- the recovery copy
    std::filesystem::path recoveryFile() const;
    void autosave(float dt);              // every frame
    // Also from the crash handler. unused: the editor closes itself because nobody uses it (an AI assistant's, in the
    // background), which the copy says. False: there are unsaved changes and they could not be written.
    bool writeRecoveryCopy(bool unused = false) noexcept;
    void removeRecoveryCopy();
    // After a project was opened: offers a copy left by an editor that did not close normally (Prompt::Recovery).
    // takeBack: one that an unused editor left is put back at once, without a question, unless the scene's file changed
    // after it. True: that happened.
    bool checkRecovery(bool takeBack = false);
    bool recoveryLeftUnused() const { return recoveryUnused_; }  // the candidate is from such an editor (else: a crash)
    const std::filesystem::path& recoveryCandidate() const { return recoveryCandidate_; }
    bool restoreRecovery();  // the copy becomes the edited scene, unsaved
    void discardRecovery();

private:
    const Project* project() const { return host_.project ? host_.project() : nullptr; }
    bool playing() const { return host_.playing && host_.playing(); }

    SelectionService& selection_;
    Host host_;
    EditScene edit_;
    float autosaveTimer_ = 0;
    std::function<void()> afterSave_;  // what waits for the unsaved-changes dialog
    void setRecoveryAside();
    std::filesystem::path recoveryCandidate_;
    bool recoveryUnused_ = false;
};

}  // namespace me::editor

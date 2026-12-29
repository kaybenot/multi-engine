#pragma once
// Recovery copies of the windows that edit a file (AssetDocument: graphs, animations, sounds, UI documents, ...), like
// the scene's (SceneService), and of scripts in the code editor. While any of them has unsaved changes, what they show is copied to
// Library/Recovery/documents.recovery.json now and then and from the crash handler. An editor that closes normally
// removes the copy; one found when a project opens is offered back. Restoring opens each file and puts the changes on
// top of it as one undo step, unsaved: the file on disk is not touched.
//
// The copies that were restored stay in documents.restored.json until the next time, for one that could not be opened.
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace me::editor {

class AssetDocument;

class DocumentRecovery {
public:
    struct Host {
        std::function<std::filesystem::path()> projectFolder;             // empty: no project is open
        std::function<int()> autosaveSeconds;                             // Preferences (<= 0: only after a crash)
        std::function<void(const std::filesystem::path& file)> openFile;  // in its editor, as a double-click would
        // the code editor's scripts: which are unsaved, what they say now, putting that back as an unsaved step
        std::function<std::vector<std::filesystem::path>()> unsavedScripts = {};
        std::function<std::string(const std::filesystem::path& file)> scriptText = {};
        std::function<bool(const std::filesystem::path& file, const std::string& text)> restoreScript = {};
    };
    struct Copy {
        std::string window;  // its title when the copy was made
        std::string kind;    // AssetDocument::recoverable
        std::filesystem::path file;
        nlohmann::json state;
    };
    void setHost(Host host) { host_ = std::move(host); }

    void update(float dt);         // every frame, between the windows' frames
    // Also from the crash handler. unused: the editor closes itself because nobody uses it (an AI assistant's, in the
    // background): the copies say so, and what an unanswered question is about stays beside them. False: something unsaved
    // could not be kept.
    bool writeCopies(bool unused = false) noexcept;
    void removeCopies();           // a normal end: nothing to recover

    // After a project was opened: the copies an editor left that did not close normally (also found()).
    const std::vector<Copy>& check();
    const std::vector<Copy>& found() const { return found_; }
    bool leftUnused() const { return !found_.empty() && unused_; }  // by an editor that closed itself (else: a crash)
    // None of the files changed after the copies were made: they can come back without a question.
    bool filesAreOlder() const;
    void restore();  // what was found: opened now, the changes put back in the next frames (update)
    void discard();

private:
    std::filesystem::path folder() const;
    std::filesystem::path copyFile() const;

    struct Waiting {
        Copy copy;
        float seconds = 0;
    };
    Host host_;
    std::vector<Copy> found_;      // waiting for the user's answer: the file is left alone
    std::vector<Waiting> waiting_;  // restored, their windows are opening
    std::vector<const AssetDocument*> written_;  // whose changes are in the file
    std::vector<std::filesystem::path> writtenScripts_;
    bool unused_ = false;  // found_ is from an editor that closed itself
    float timer_ = 0;
};

}  // namespace me::editor

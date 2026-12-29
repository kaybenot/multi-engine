#include "DocumentRecovery.h"

#include <algorithm>
#include <utility>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {
constexpr const char* kScript = "Script";  // the kind of the code editor's files (their state: the text)
constexpr float kOpenSeconds = 20;  // a window that did not show its file by then will not

std::vector<const AssetDocument*> unsavedDocuments() {
    std::vector<const AssetDocument*> out;
    for (const AssetDocument* d : AssetDocument::all())  // dirty(), not unsaved(): an edit in progress goes on
        if (d->dirty() && !d->recoveryFile().empty()) out.push_back(d);
    return out;
}
}  // namespace

fs::path DocumentRecovery::folder() const {
    const fs::path project = host_.projectFolder ? host_.projectFolder() : fs::path();
    return project.empty() ? project : project / "Library" / "Recovery";
}

fs::path DocumentRecovery::copyFile() const {
    const fs::path f = folder();
    return f.empty() ? f : f / "documents.recovery.json";
}

void DocumentRecovery::update(float dt) {
    if (folder().empty()) return;
    for (size_t i = 0; i < waiting_.size();) {
        Waiting& w = waiting_[i];
        w.seconds += dt;
        bool done = false;
        for (AssetDocument* d : AssetDocument::all())
            if (d->recoveryKind() == w.copy.kind && d->recoveryFile().lexically_normal() == w.copy.file.lexically_normal()) {
                d->restoreCopy(w.copy.state, tr("Restore unsaved changes"));
                logInfo("{}", trf("Unsaved changes restored: {}. Save the file to keep them.", pathToUtf8(w.copy.file.filename())));
                done = true;
                break;
            }
        if (!done && w.seconds > kOpenSeconds) {
            logError("{}", trf("The unsaved changes of {} could not be restored; they are in {}", pathToUtf8(w.copy.file.filename()),
                               pathToUtf8(folder() / "documents.restored.json")));
            done = true;
        }
        if (done) waiting_.erase(waiting_.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }

    if (!found_.empty()) return;
    const std::vector<const AssetDocument*> unsaved = unsavedDocuments();
    const std::vector<fs::path> scripts = host_.unsavedScripts ? host_.unsavedScripts() : std::vector<fs::path>();
    if (unsaved.empty() && scripts.empty()) {
        timer_ = 0;
        if (!written_.empty() || !writtenScripts_.empty()) removeCopies();
        return;
    }
    const int seconds = host_.autosaveSeconds ? host_.autosaveSeconds() : 0;
    if (seconds <= 0) return;
    // one of the copies was saved or given up: it must not come back over the newer file
    const bool gone = std::any_of(written_.begin(), written_.end(),
                                  [&](const AssetDocument* d) { return std::find(unsaved.begin(), unsaved.end(), d) == unsaved.end(); }) ||
                      std::any_of(writtenScripts_.begin(), writtenScripts_.end(),
                                  [&](const fs::path& f) { return std::find(scripts.begin(), scripts.end(), f) == scripts.end(); });
    timer_ += dt;
    if (!gone && timer_ < static_cast<float>(seconds)) return;
    timer_ = 0;
    writeCopies();
}

bool DocumentRecovery::writeCopies(bool unused) noexcept {
    try {
        const fs::path file = copyFile();
        if (file.empty()) return true;
        if (!found_.empty() && !unused) return false;
        const fs::path project = host_.projectFolder();
        json copies = json::array();
        std::vector<const AssetDocument*> written;
        std::vector<fs::path> writtenScripts;
        bool complete = true;
        for (const AssetDocument* d : unsavedDocuments()) {
            try {
                const fs::path relative = d->recoveryFile().lexically_relative(project);
                copies.push_back({{"window", d->name()}, {"kind", d->recoveryKind()}, {"file", pathToUtf8(relative.generic_u8string())}, {"state", d->copy()}});
                written.push_back(d);
            } catch (...) {
                complete = false;  // the others are still worth keeping
            }
        }
        if (host_.unsavedScripts && host_.scriptText)
            for (const fs::path& script : host_.unsavedScripts()) {
                const fs::path relative = script.lexically_relative(project);
                if (relative.empty() || *relative.begin() == "..") {
                    complete = false;  // not the project's
                    continue;
                }
                copies.push_back({{"window", tr("Code editor")},
                                  {"kind", kScript},
                                  {"file", pathToUtf8(relative.generic_u8string())},
                                  {"state", host_.scriptText(script)}});
                writtenScripts.push_back(script);
            }
        if (unused)
            for (const AssetDocument* d : AssetDocument::all()) complete &= !d->dirty() || !d->recoveryFile().empty();  // a new one without a file
        if (copies.empty()) return complete;
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        if (!found_.empty()) {
            // Nobody answered the question about older copies: those of other files are asked about again together with
            // these, and all of them stay in a file of their own.
            for (const Copy& c : found_) {
                const std::string relative = pathToUtf8(c.file.lexically_relative(project).generic_u8string());
                const bool newer = std::any_of(copies.begin(), copies.end(), [&](const json& n) { return n["kind"] == c.kind && n["file"] == relative; });
                if (!newer) copies.push_back({{"window", c.window}, {"kind", c.kind}, {"file", relative}, {"state", c.state}});
            }
            fs::rename(file, folder() / "documents.unanswered.json", ec);
        }
        // a crash while writing must not cost the copy that is there
        const fs::path fresh = fs::path(file).concat(".new");
        json data{{"documents", copies}};
        if (unused) data["unused"] = true;
        if (!scene::writeJson(fresh, data)) return false;
        fs::rename(fresh, file, ec);
        if (ec) return false;
        written_ = std::move(written);
        writtenScripts_ = std::move(writtenScripts);
        return complete;
    } catch (...) {
        return false;  // best effort (this also runs from the crash handler)
    }
}

void DocumentRecovery::removeCopies() {
    written_.clear();
    writtenScripts_.clear();
    waiting_.clear();
    timer_ = 0;
    if (!found_.empty()) {  // nobody answered: asked again next time
        found_.clear();
        return;
    }
    std::error_code ec;
    if (const fs::path file = copyFile(); !file.empty()) fs::remove(file, ec);
}

const std::vector<DocumentRecovery::Copy>& DocumentRecovery::check() {
    found_.clear();
    unused_ = false;
    std::error_code ec;
    const fs::path file = copyFile();
    json data;
    if (file.empty() || !fs::exists(file, ec)) return found_;
    if (scene::readJson(file, data) && data.is_object() && data.contains("documents") && data["documents"].is_array())
        for (const json& c : data["documents"]) {
            if (!c.is_object() || !c.contains("state")) continue;
            Copy copy{c.value("window", std::string()), c.value("kind", std::string()), host_.projectFolder() / pathFromUtf8(c.value("file", std::string())),
                      c["state"]};
            if (!copy.kind.empty() && fs::is_regular_file(copy.file, ec)) found_.push_back(std::move(copy));
        }
    unused_ = data.is_object() && data.value("unused", false);
    if (found_.empty()) fs::remove(file, ec);
    return found_;
}

bool DocumentRecovery::filesAreOlder() const {
    std::error_code ec;
    const fs::file_time_type made = fs::last_write_time(copyFile(), ec);
    return !ec && std::all_of(found_.begin(), found_.end(), [&](const Copy& c) { return fs::last_write_time(c.file, ec) <= made; });
}

void DocumentRecovery::restore() {
    std::error_code ec;
    fs::rename(copyFile(), folder() / "documents.restored.json", ec);
    for (Copy& c : std::exchange(found_, {})) {
        if (c.kind == kScript) {
            if (host_.restoreScript && c.state.is_string() && host_.restoreScript(c.file, c.state.get<std::string>()))
                logInfo("{}", trf("Unsaved changes restored: {}. Save the file to keep them.", pathToUtf8(c.file.filename())));
            else
                logError("{}", trf("The unsaved changes of {} could not be restored; they are in {}", pathToUtf8(c.file.filename()),
                                   pathToUtf8(folder() / "documents.restored.json")));
            continue;
        }
        bool opened = false;
        for (AssetDocument* d : AssetDocument::all())  // a window of its own that is always there
            if (d->recoveryKind() == c.kind && d->openForRecovery(c.file, c.state)) {
                opened = true;
                break;
            }
        if (!opened && host_.openFile) host_.openFile(c.file);
        waiting_.push_back({std::move(c), 0});
    }
}

void DocumentRecovery::discard() {
    found_.clear();
    std::error_code ec;
    fs::remove(copyFile(), ec);
}

}  // namespace me::editor

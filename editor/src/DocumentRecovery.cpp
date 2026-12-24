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
    if (unsaved.empty()) {
        timer_ = 0;
        if (!written_.empty()) removeCopies();
        return;
    }
    const int seconds = host_.autosaveSeconds ? host_.autosaveSeconds() : 0;
    if (seconds <= 0) return;
    // one of the copies was saved or given up: it must not come back over the newer file
    const bool gone = std::any_of(written_.begin(), written_.end(),
                                  [&](const AssetDocument* d) { return std::find(unsaved.begin(), unsaved.end(), d) == unsaved.end(); });
    timer_ += dt;
    if (!gone && timer_ < static_cast<float>(seconds)) return;
    timer_ = 0;
    writeCopies();
}

void DocumentRecovery::writeCopies() noexcept {
    try {
        const fs::path file = copyFile();
        if (file.empty() || !found_.empty()) return;
        const fs::path project = host_.projectFolder();
        json copies = json::array();
        std::vector<const AssetDocument*> written;
        for (const AssetDocument* d : unsavedDocuments()) {
            try {
                const fs::path relative = d->recoveryFile().lexically_relative(project);
                copies.push_back({{"window", d->name()}, {"kind", d->recoveryKind()}, {"file", pathToUtf8(relative.generic_u8string())}, {"state", d->copy()}});
                written.push_back(d);
            } catch (...) {
                // the others are still worth keeping
            }
        }
        if (copies.empty()) return;
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        // a crash while writing must not cost the copy that is there
        const fs::path fresh = fs::path(file).concat(".new");
        if (!scene::writeJson(fresh, json{{"documents", copies}})) return;
        fs::rename(fresh, file, ec);
        if (!ec) written_ = std::move(written);
    } catch (...) {
        // best effort (this also runs from the crash handler)
    }
}

void DocumentRecovery::removeCopies() {
    written_.clear();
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
    if (found_.empty()) fs::remove(file, ec);
    return found_;
}

void DocumentRecovery::restore() {
    std::error_code ec;
    fs::rename(copyFile(), folder() / "documents.restored.json", ec);
    for (Copy& c : std::exchange(found_, {})) {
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

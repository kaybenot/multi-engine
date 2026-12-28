// Code editor: documents, files on disk and the language server (see CodeEditor.h).
// Editing commands: CodeEditorEdit.cpp. Drawing and input: CodeEditorDraw.cpp.
#include "CodeEditor.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "me/editor/EditorUi.h"
#include "me/core/Log.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {
// j[key] without asserting on a missing key or a non-object
const Json& at(const Json& j, const char* key) {
    static const Json null;
    if (j.is_object()) {
        auto it = j.find(key);
        if (it != j.end()) return *it;
    }
    return null;
}
}  // namespace

CodeEditor::CodeEditor() = default;

CodeEditor::~CodeEditor() { stopServer(); }

// ============================================================================ project

void CodeEditor::openProject(const fs::path& projectRoot, const fs::path& engineDir, const std::string& language) {
    closeProject();
    projectRoot_ = projectRoot;
    engineDir_ = engineDir;
    language_ = language.empty() ? "en" : language;
    watched_.clear();
    watchFiles(true);
    restarts_ = 0;
    if (serverEnabled_) startServer();
}

void CodeEditor::closeProject() {
    stopServer();
    docs_.clear();
    scrolledDoc_ = nullptr;
    active_ = -1;
    references_.clear();
    referencesOpen_ = false;
    closeCompletion();
    hover_ = Hover{};
    projectRoot_.clear();
}

void CodeEditor::setLanguage(const std::string& code) {
    if (code == language_) return;
    language_ = code;
    if (lsp_ && lsp_->ready()) lsp_->notify("workspace/didChangeConfiguration", {{"settings", {{"language", language_}}}});
}

Json CodeEditor::settings() const { return {{"fontSize", fontSize_}, {"server", serverEnabled_}, {"tabSize", tabSize_}}; }

void CodeEditor::applySettings(const Json& s) {
    if (!s.is_object()) return;
    fontSize_ = std::clamp(s.value("fontSize", fontSize_), 9.0f, 40.0f);
    tabSize_ = std::clamp(s.value("tabSize", tabSize_), 2, 8);
    serverEnabled_ = s.value("server", serverEnabled_);
}

void CodeEditor::setServerEnabled(bool enabled) {
    if (enabled == serverEnabled_) return;
    serverEnabled_ = enabled;
    restarts_ = 0;
    if (enabled && !projectRoot_.empty()) startServer();
    if (!enabled) stopServer();
}

std::string CodeEditor::serverStatus() const {
    if (!serverEnabled_) return tr("C# assistance is off");
    if (serverState_ == "ready") return tr("C# ready");
    if (serverState_ == "loading" || serverState_ == "starting") return tr("C# loading the project...");
    if (serverState_ == "missing") return tr("C# server not built (run build.bat)");
    if (serverState_ == "warning") return tr("C# ready (with warnings)");
    if (serverState_ == "error" || serverState_ == "failed") return tr("C# server error");
    if (serverState_ == "restarting") return tr("C# server restarting...");
    return tr("C# off");
}

bool CodeEditor::serverRequest(const std::string& method, Json params, std::function<void(const Json& result, const Json* error)> done,
                               std::string* whyNot) {
    auto fail = [whyNot](std::string reason) {
        if (whyNot) *whyNot = std::move(reason);
        return false;
    };
    if (projectRoot_.empty()) return fail("No project is open.");
    if (!serverEnabled_) return fail("C# assistance is switched off in the editor (the code editor's C# language server); the user can turn it on.");
    if (serverState_ == "missing") return fail("The C# language server is not built (bin/tools/Engine.Tools.dll): build the engine with build.bat.");
    if (!lsp_ || lsp_->state() == LspClient::State::Failed || lsp_->state() == LspClient::State::Stopped)
        return fail("The C# language server is not running (" + serverState_ + "); try again in a few seconds.");
    lsp_->request(method, std::move(params), std::move(done));
    return true;
}

// ============================================================================ documents

CodeEditor::OpenDoc* CodeEditor::active() {
    return active_ >= 0 && active_ < static_cast<int>(docs_.size()) ? &docs_[static_cast<size_t>(active_)] : nullptr;
}

int CodeEditor::findIndex(const fs::path& file) const {
    for (size_t i = 0; i < docs_.size(); ++i)
        if (samePath(docs_[i].doc->path(), file)) return static_cast<int>(i);
    return -1;
}

CodeEditor::OpenDoc* CodeEditor::find(const fs::path& file) {
    int i = findIndex(file);
    return i < 0 ? nullptr : &docs_[static_cast<size_t>(i)];
}

bool CodeEditor::isOpen(const fs::path& file) const { return findIndex(file) >= 0; }

bool CodeEditor::open(const fs::path& file, int line, int column) {
    int index = findIndex(file);
    if (index < 0) {
        auto doc = std::make_unique<CodeDocument>();
        std::string error;
        if (!doc->load(file, &error)) {
            logError("{}", error);
            return false;
        }
        docs_.push_back(OpenDoc{std::move(doc)});
        index = static_cast<int>(docs_.size()) - 1;
    }
    active_ = index;
    requestedTab_ = index;
    OpenDoc& d = docs_[static_cast<size_t>(index)];
    if (line > 0) {
        // 1-based, column in characters
        TextPos p{line - 1, 0};
        p = d.doc->clamp(p);
        for (int c = 1; c < column && p.column < static_cast<int>(d.doc->line(p.line).size()); ++c) p = d.doc->next(p);
        setCursor(d, p, false);
        d.view.centerCursor = true;
    }
    focusText_ = true;
    focusWindowFrames_ = 3;
    if (host_.showWindow) host_.showWindow();
    return true;
}

void CodeEditor::closeDoc(int index) {
    if (index < 0 || index >= static_cast<int>(docs_.size())) return;
    OpenDoc& d = docs_[static_cast<size_t>(index)];
    if (d.sentOpen && lsp_ && lsp_->ready()) lsp_->notify("textDocument/didClose", {{"textDocument", {{"uri", pathToUri(d.doc->path())}}}});
    docs_.erase(docs_.begin() + index);
    scrolledDoc_ = nullptr;
    if (active_ >= static_cast<int>(docs_.size())) active_ = static_cast<int>(docs_.size()) - 1;
    else if (active_ > index) --active_;
    requestedTab_ = active_;
    closeCompletion();
    hover_.visible = false;
}

bool CodeEditor::saveDoc(OpenDoc& d) {
    std::string error;
    if (!d.doc->save(&error)) {
        logError("{}", trf("Cannot save {}: {}", d.doc->fileName(), error));
        return false;
    }
    d.changedOnDisk = false;
    watched_[pathToUtf8(d.doc->path())] = d.doc->diskTime();  // our own write is not "changed outside"
    if (d.sentOpen && lsp_ && lsp_->ready()) lsp_->notify("textDocument/didSave", {{"textDocument", {{"uri", pathToUri(d.doc->path())}}}});
    status_ = trf("Saved {}", d.doc->fileName());
    statusTime_ = time_;
    if (host_.filesSaved) host_.filesSaved();
    return true;
}

bool CodeEditor::hasUnsaved() const {
    return std::any_of(docs_.begin(), docs_.end(), [](const OpenDoc& d) { return d.doc->dirty(); });
}

bool CodeEditor::saveAll() {
    bool ok = true;
    for (OpenDoc& d : docs_)
        if (d.doc->dirty()) ok = saveDoc(d) && ok;
    return ok;
}

std::vector<fs::path> CodeEditor::unsavedFiles() const {
    std::vector<fs::path> files;
    for (const OpenDoc& d : docs_)
        if (d.doc->dirty()) files.push_back(d.doc->path());
    return files;
}

std::string CodeEditor::textOf(const fs::path& file) const {
    const int index = findIndex(file);
    return index < 0 ? std::string() : docs_[static_cast<size_t>(index)].doc->text();
}

bool CodeEditor::restoreText(const fs::path& file, const std::string& text) {
    if (!open(file)) return false;
    OpenDoc& d = *active();
    d.doc->beginEdit(selection(d));
    d.doc->replace({{0, 0}, d.doc->endPos()}, text);
    setCursor(d, {0, 0}, false);
    d.doc->endEdit(selection(d));
    return true;
}

void CodeEditor::runOrAskToSave(std::function<void()> action) {
    if (!hasUnsaved()) {
        action();
        return;
    }
    afterSave_ = std::move(action);
    askSave_ = true;
}

void CodeEditor::drawModals() {
    const char* title = tr("Unsaved scripts");
    std::string id = std::string(title) + "###CodeEditorUnsaved";
    if (askSave_) {
        ImGui::OpenPopup(id.c_str());
        askSave_ = false;
    }
    if (!ImGui::BeginPopupModal(id.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted(tr("These files have unsaved changes:"));
    for (const OpenDoc& d : docs_)
        if (d.doc->dirty()) ImGui::BulletText("%s", d.doc->fileName().c_str());
    ImGui::Spacing();
    if (ui::button(tr("Save all"))) {
        ImGui::CloseCurrentPopup();
        if (saveAll() && afterSave_) afterSave_();
        afterSave_ = nullptr;
    }
    ImGui::SameLine();
    if (ui::button(tr("Don't save"))) {
        ImGui::CloseCurrentPopup();
        // forget the changes: reload from disk so nothing asks again
        for (OpenDoc& d : docs_)
            if (d.doc->dirty()) {
                d.doc->load(d.doc->path());
                d.sentOpen = false;
            }
        if (afterSave_) afterSave_();
        afterSave_ = nullptr;
    }
    ImGui::SameLine();
    if (ui::button(tr("Cancel"))) {
        ImGui::CloseCurrentPopup();
        afterSave_ = nullptr;
    }
    ImGui::EndPopup();
}

// ============================================================================ files changed on disk

void CodeEditor::onFilesChanged() {
    watchFiles(false);
    for (OpenDoc& d : docs_) {
        std::error_code ec;
        auto t = fs::last_write_time(d.doc->path(), ec);
        if (ec || t == d.doc->diskTime()) continue;
        if (d.doc->dirty()) {
            d.changedOnDisk = true;
            continue;
        }
        View keep = d.view;
        if (d.doc->load(d.doc->path())) {
            d.view = keep;
            d.view.cursor = d.doc->clamp(d.view.cursor);
            d.view.anchor = d.doc->clamp(d.view.anchor);
            if (d.sentOpen && lsp_ && lsp_->ready()) {
                lsp_->notify("textDocument/didChange", {{"textDocument", {{"uri", pathToUri(d.doc->path())}, {"version", d.doc->version()}}},
                                                        {"contentChanges", Json::array({{{"text", d.doc->text()}}})}});
                d.sentVersion = d.doc->version();
            }
        }
    }
}

// Files the language server must know about: scripts, projects, settings. It does not watch
// the disk itself (the editor already does), so changes made outside (git, Explorer, VS Code)
// are reported here.
void CodeEditor::watchFiles(bool initial) {
    if (projectRoot_.empty()) return;
    std::unordered_map<std::string, fs::file_time_type> now;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(projectRoot_, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::path& p = it->path();
        if (it->is_directory(ec)) {
            std::string name = pathToUtf8(p.filename());
            if (name == "Library" || name == "Builds" || name == "bin" || name == "obj" || name == ".git" || name == ".vs" || name == "Assets")
                it.disable_recursion_pending();
            continue;
        }
        std::string ext = p.extension().string();
        if (ext != ".cs" && ext != ".csproj" && ext != ".props" && ext != ".targets" && ext != ".editorconfig" && p.filename() != ".editorconfig") continue;
        now[pathToUtf8(p)] = it->last_write_time(ec);
    }
    if (!initial && lsp_ && lsp_->ready()) {
        Json changes = Json::array();
        for (auto& [path, time] : now) {
            auto old = watched_.find(path);
            if (old == watched_.end()) changes.push_back({{"uri", pathToUri(pathFromUtf8(path))}, {"type", 1}});
            else if (old->second != time) changes.push_back({{"uri", pathToUri(pathFromUtf8(path))}, {"type", 2}});
        }
        for (auto& [path, time] : watched_)
            if (!now.count(path)) changes.push_back({{"uri", pathToUri(pathFromUtf8(path))}, {"type", 3}});
        if (!changes.empty()) lsp_->notify("workspace/didChangeWatchedFiles", {{"changes", changes}});
    }
    watched_ = std::move(now);
}

// ============================================================================ language server

void CodeEditor::startServer() {
    stopServer();
    if (projectRoot_.empty()) return;
    fs::path tool = engineDir_ / "bin" / "tools" / "Engine.Tools.dll";
    std::error_code ec;
    if (!fs::exists(tool, ec)) {
        serverState_ = "missing";
        serverMessage_ = trf("{} not found: build the engine (build.bat).", pathToUtf8(tool));
        return;
    }
    lsp_ = std::make_unique<LspClient>();
    Json options = {{"engineDir", pathToUtf8(engineDir_)}, {"language", language_}};
    std::string error;
    if (!lsp_->start("dotnet", {pathToUtf8(tool), "lsp", "--engine", pathToUtf8(engineDir_)}, projectRoot_, options, &error)) {
        serverState_ = "failed";
        serverMessage_ = trf("Cannot start the C# language server: {}", error);
        logWarn("{}", serverMessage_);
        lsp_.reset();
        return;
    }
    serverState_ = "starting";
    serverMessage_.clear();
    for (OpenDoc& d : docs_) {
        d.sentOpen = false;
        d.semanticVersion = -1;
    }
}

void CodeEditor::stopServer() {
    if (lsp_) lsp_->stop();
    lsp_.reset();
    serverState_ = serverEnabled_ ? "off" : "disabled";
    for (OpenDoc& d : docs_) d.sentOpen = false;
}

Json CodeEditor::textDocument(const OpenDoc& d) const { return {{"uri", pathToUri(d.doc->path())}}; }

Json CodeEditor::position(const TextPos& p) const { return {{"line", p.line}, {"character", p.column}}; }

TextPos CodeEditor::toPos(const Json& j) {
    if (!j.is_object()) return {};
    return {j.value("line", 0), j.value("character", 0)};
}

TextRange CodeEditor::toRange(const Json& j) {
    if (!j.is_object()) return {};
    return {toPos(at(j, "start")), toPos(at(j, "end"))};
}

void CodeEditor::sendOpen(OpenDoc& d) {
    lsp_->notify("textDocument/didOpen", {{"textDocument",
                                           {{"uri", pathToUri(d.doc->path())},
                                            {"languageId", "csharp"},
                                            {"version", d.doc->version()},
                                            {"text", d.doc->text()}}}});
    d.doc->takeChanges();
    d.sentOpen = true;
    d.sentVersion = d.doc->version();
    d.semanticVersion = -1;
    d.semanticDue = time_;
}

void CodeEditor::syncDocuments() {
    const bool ready = lsp_ && lsp_->ready();
    for (OpenDoc& d : docs_) {
        if (!d.doc->isCSharp() || !ready) {
            d.doc->takeChanges();
            continue;
        }
        if (!d.sentOpen) {
            sendOpen(d);
            continue;
        }
        if (d.doc->version() == d.sentVersion) continue;
        auto changes = d.doc->takeChanges();
        Json list = Json::array();
        for (auto& c : changes)
            list.push_back({{"range", {{"start", position(c.range.start)}, {"end", position(c.range.end)}}}, {"text", c.text}});
        if (!list.empty())
            lsp_->notify("textDocument/didChange", {{"textDocument", {{"uri", pathToUri(d.doc->path())}, {"version", d.doc->version()}}},
                                                    {"contentChanges", list}});
        d.sentVersion = d.doc->version();
        d.semanticDue = time_ + 0.35;
    }
}

void CodeEditor::requestSemanticTokens(OpenDoc& d) {
    if (!lsp_ || !lsp_->ready() || !d.sentOpen || semanticLegend_.empty()) return;
    if (d.semanticRequest) lsp_->cancel(d.semanticRequest);
    const int version = d.doc->version();
    d.semanticVersion = version;
    fs::path file = d.doc->path();
    d.semanticRequest = lsp_->request("textDocument/semanticTokens/full", {{"textDocument", textDocument(d)}}, [this, file, version](const Json& result, const Json*) {
        OpenDoc* doc = find(file);
        if (!doc) return;
        doc->semanticRequest = 0;
        if (!result.is_object() || !result.contains("data")) return;
        const Json& data = result["data"];
        std::vector<std::vector<Token>> lines(static_cast<size_t>(doc->doc->lineCount()));
        int line = 0, column = 0;
        for (size_t i = 0; i + 4 < data.size(); i += 5) {
            int dl = data[i].get<int>(), dc = data[i + 1].get<int>(), len = data[i + 2].get<int>(), type = data[i + 3].get<int>();
            line += dl;
            column = dl ? dc : column + dc;
            if (line < 0 || line >= static_cast<int>(lines.size()) || type < 0 || type >= static_cast<int>(semanticLegend_.size())) continue;
            const std::string& name = semanticLegend_[static_cast<size_t>(type)];
            TokenKind kind = TokenKind::Count;
            if (name == "namespace") kind = TokenKind::Namespace;
            else if (name == "class" || name == "type") kind = TokenKind::Class;
            else if (name == "struct") kind = TokenKind::Struct;
            else if (name == "interface") kind = TokenKind::Interface;
            else if (name == "enum") kind = TokenKind::Enum;
            else if (name == "delegate") kind = TokenKind::Delegate;
            else if (name == "typeParameter") kind = TokenKind::TypeParameter;
            else if (name == "method" || name == "function") kind = TokenKind::Method;
            else if (name == "property") kind = TokenKind::Property;
            else if (name == "field") kind = TokenKind::Field;
            else if (name == "constant") kind = TokenKind::Constant;
            else if (name == "enumMember") kind = TokenKind::EnumMember;
            else if (name == "event") kind = TokenKind::Event;
            else if (name == "variable") kind = TokenKind::Local;
            else if (name == "parameter") kind = TokenKind::Parameter;
            else if (name == "label") kind = TokenKind::Label;
            else if (name == "excluded") kind = TokenKind::Excluded;
            else if (name == "preprocessor") kind = TokenKind::Preprocessor;
            else if (name == "xmlDoc") kind = TokenKind::XmlDoc;
            else if (name == "stringEscape") kind = TokenKind::StringEscape;
            if (kind != TokenKind::Count) lines[static_cast<size_t>(line)].push_back({column, column + len, kind});
        }
        doc->doc->setSemanticTokens(version, std::move(lines));
    });
}

void CodeEditor::update(float dt) {
    time_ += dt;
    if (lsp_) {
        if (lsp_->crashed()) {
            lsp_->stop();  // joins the readers: the error output is complete
            const std::string output = lsp_->errorOutput();
            lsp_.reset();
            if (restarts_ < kRestartsBeforeError) {
                logWarn("{}", tr("The C# language server stopped; restarting it."));
                serverState_ = "restarting";
            } else {
                // it does not start at all (e.g. its .NET runtime is not installed): say why, keep trying quietly
                serverMessage_ = trf("The C# language server keeps stopping:\n{}", output);
                if (serverState_ != "failed") logError("{}", serverMessage_);
                serverState_ = "failed";
            }
            restartAt_ = time_ + std::min(30.0, 2.0 * (1 << std::min(restarts_, 4)));
            ++restarts_;
            for (OpenDoc& d : docs_) d.sentOpen = false;
        } else {
            if (lsp_->ready() && semanticLegend_.empty()) {
                const Json& legend = at(at(at(lsp_->capabilities(), "semanticTokensProvider"), "legend"), "tokenTypes");
                if (legend.is_array())
                    for (const Json& t : legend) semanticLegend_.push_back(t.get<std::string>());
            }
            if (lsp_->ready() && (serverState_ == "starting" || serverState_ == "failed")) {
                serverState_ = "loading";
                serverMessage_.clear();
            }
            lsp_->poll([this](const std::string& method, const Json& params) { onNotification(method, params); });
        }
    } else if ((serverState_ == "restarting" || (serverState_ == "failed" && restarts_ > 0)) && time_ >= restartAt_ &&
               serverEnabled_ && !projectRoot_.empty()) {
        restartAt_ = time_ + 30.0;  // the next try if the process cannot even be started
        const bool failing = restarts_ > kRestartsBeforeError;
        const std::string message = serverMessage_;
        startServer();
        if (failing && serverState_ == "starting") {  // the error stays on screen until the server answers
            serverState_ = "failed";
            serverMessage_ = message;
        }
    }

    syncDocuments();
    for (OpenDoc& d : docs_)
        if (d.doc->isCSharp() && d.sentOpen && d.doc->version() != d.semanticVersion && time_ >= d.semanticDue) requestSemanticTokens(d);

    // other programs (git, VS Code, Explorer) may change the scripts at any time
    watchTimer_ += dt;
    if (watchTimer_ > 2.0 && !projectRoot_.empty()) {
        watchTimer_ = 0;
        onFilesChanged();
    }
}

void CodeEditor::onNotification(const std::string& method, const Json& params) {
    if (method == "multiEngine/status") {
        serverState_ = params.value("state", serverState_);
        serverMessage_ = params.value("message", "");
        if (serverState_ == "ready" || serverState_ == "warning") restarts_ = 0;
        if (serverState_ == "ready" || serverState_ == "warning")
            for (OpenDoc& d : docs_) d.semanticDue = time_;  // colors again, now with the whole project
        return;
    }
    if (method == "textDocument/publishDiagnostics") {
        OpenDoc* d = find(uriToPath(params.value("uri", "")));
        if (!d) return;
        d->doc->diagnostics.clear();
        for (const Json& j : params.value("diagnostics", Json::array())) {
            Diagnostic diag;
            diag.range = toRange(at(j, "range"));
            diag.severity = j.value("severity", 1);
            if (j.contains("code")) diag.code = at(j, "code").is_string() ? at(j, "code").get<std::string>() : at(j, "code").dump();
            diag.message = j.value("message", "");
            diag.source = j.value("source", "");
            if (at(j, "codeDescription").is_object()) diag.href = at(j, "codeDescription").value("href", "");
            if (at(j, "tags").is_array())
                for (const Json& t : at(j, "tags")) {
                    if (t == 1) diag.unnecessary = true;
                    if (t == 2) diag.deprecated = true;
                }
            d->doc->diagnostics.push_back(std::move(diag));
        }
        return;
    }
    if (method == "window/logMessage" || method == "window/showMessage") {
        int type = params.value("type", 4);
        std::string message = params.value("message", "");
        if (type <= 1) logError("C#: {}", message);
        else if (type == 2) logWarn("C#: {}", message);
        else logDebug("C#: {}", message);
    }
}

// ============================================================================ applying edits from the server

void CodeEditor::applyTextEdits(OpenDoc& d, const Json& edits, bool moveCursor) {
    if (!edits.is_array() || edits.empty()) return;
    struct E {
        TextRange range;
        std::string text;
    };
    std::vector<E> list;
    for (const Json& e : edits) list.push_back({toRange(at(e, "range")), e.value("newText", "")});
    // from the end, so earlier ranges stay valid
    std::stable_sort(list.begin(), list.end(), [](const E& a, const E& b) { return a.range.start > b.range.start; });
    CodeDocument& doc = *d.doc;
    doc.beginEdit(selection(d));
    TextPos last = d.view.cursor;
    for (const E& e : list) last = doc.replace(e.range, e.text);
    if (moveCursor) setCursor(d, last, false);
    else {
        d.view.cursor = doc.clamp(d.view.cursor);
        d.view.anchor = doc.clamp(d.view.anchor);
    }
    doc.endEdit(selection(d));
}

void CodeEditor::applyWorkspaceEdit(const Json& edit, const std::string& label) {
    if (!edit.is_object()) return;
    int files = 0, count = 0;
    auto applyTo = [&](const std::string& uri, const Json& edits) {
        fs::path file = uriToPath(uri);
        OpenDoc* d = find(file);
        if (!d) {
            // open it in a tab (left unsaved, like any edit: review, then Ctrl+Shift+S)
            auto doc = std::make_unique<CodeDocument>();
            if (!doc->load(file)) return;
            docs_.push_back(OpenDoc{std::move(doc)});
            d = &docs_.back();
        }
        applyTextEdits(*d, edits, false);
        ++files;
        count += static_cast<int>(edits.size());
    };
    const OpenDoc* before = active();
    fs::path activeFile = before ? before->doc->path() : fs::path();
    if (edit.contains("documentChanges"))
        for (const Json& change : at(edit, "documentChanges"))
            if (at(change, "textDocument").is_object()) applyTo(at(change, "textDocument").value("uri", ""), at(change, "edits"));
    if (at(edit, "changes").is_object())
        for (auto& [uri, edits] : at(edit, "changes").items()) applyTo(uri, edits);
    if (!activeFile.empty()) active_ = findIndex(activeFile);  // docs_ may have grown
    if (!label.empty() && count > 0) {
        status_ = trf("{}: {} changes in {} files", label, count, files);
        statusTime_ = time_;
    }
}

void CodeEditor::gotoLocation(const Json& location) {
    Json loc = location.is_array() ? (location.empty() ? Json() : location[0]) : location;
    if (!loc.is_object()) return;
    std::string uri = loc.contains("targetUri") ? loc.value("targetUri", "") : loc.value("uri", "");
    TextRange range = toRange(loc.contains("targetSelectionRange") ? at(loc, "targetSelectionRange") : at(loc, "range"));
    if (uri.empty() || !open(uriToPath(uri))) return;
    if (OpenDoc* d = active()) {
        setCursor(*d, d->doc->clamp(range.start), false);
        d->view.centerCursor = true;
    }
}

// ============================================================================ requests

void CodeEditor::requestDefinition(TextPos at) {
    OpenDoc* d = active();
    if (!d || !lsp_ || !lsp_->ready()) return;
    lsp_->request("textDocument/definition", {{"textDocument", textDocument(*d)}, {"position", position(at)}}, [this](const Json& result, const Json*) {
        if (result.is_null() || (result.is_array() && result.empty())) {
            status_ = tr("No definition found (press F1 for the documentation).");
            statusTime_ = time_;
            return;
        }
        gotoLocation(result);
    });
}

void CodeEditor::requestReferences() {
    OpenDoc* d = active();
    if (!d || !lsp_ || !lsp_->ready()) return;
    std::string word = d->doc->textIn(wordAt(*d->doc, d->view.cursor));
    lsp_->request("textDocument/references",
                  {{"textDocument", textDocument(*d)}, {"position", position(d->view.cursor)}, {"context", {{"includeDeclaration", true}}}},
                  [this, word](const Json& result, const Json*) {
                      references_.clear();
                      if (result.is_array())
                          for (const Json& loc : result) {
                              Reference r;
                              r.file = uriToPath(loc.value("uri", ""));
                              r.range = toRange(at(loc, "range"));
                              if (OpenDoc* open = find(r.file)) {
                                  if (r.range.start.line < open->doc->lineCount()) r.preview = open->doc->line(r.range.start.line);
                              } else {
                                  CodeDocument tmp;
                                  if (tmp.load(r.file) && r.range.start.line < tmp.lineCount()) r.preview = tmp.line(r.range.start.line);
                              }
                              references_.push_back(std::move(r));
                          }
                      referencesTitle_ = trf("{} usages of '{}'", references_.size(), word);
                      referencesOpen_ = true;
                  });
}

void CodeEditor::requestDocUrl() {
    OpenDoc* d = active();
    if (!d) return;
    std::string word = d->doc->textIn(wordAt(*d->doc, d->view.cursor));
    auto fallback = [this, word] {
        // no page for it: the documentation's search
        fs::path index = engineDir_ / "bin" / "docs" / language_ / "index.html";
        std::error_code ec;
        if (!fs::exists(index, ec)) index = engineDir_ / "bin" / "docs" / "en" / "index.html";
        if (!fs::exists(index, ec)) {
            status_ = tr("The documentation is not generated yet: build the engine (build.bat).");
            statusTime_ = time_;
            return;
        }
        openUrl(pathToUri(index) + (word.empty() ? "" : "?q=" + word));
    };
    if (!lsp_ || !lsp_->ready() || !d->doc->isCSharp()) {
        fallback();
        return;
    }
    lsp_->request("multiEngine/docUrl", {{"textDocument", textDocument(*d)}, {"position", position(d->view.cursor)}},
                  [fallback](const Json& result, const Json*) {
                      if (result.is_object() && result.contains("url")) openUrl(result["url"].get<std::string>());
                      else fallback();
                  });
}

void CodeEditor::requestCodeActions() {
    OpenDoc* d = active();
    if (!d || !lsp_ || !lsp_->ready()) return;
    TextRange range{std::min(d->view.cursor, d->view.anchor), std::max(d->view.cursor, d->view.anchor)};
    Json diags = Json::array();
    for (const Diagnostic& diag : d->doc->diagnostics)
        if (diag.range.start.line <= range.start.line && diag.range.end.line >= range.start.line)
            diags.push_back({{"range", {{"start", position(diag.range.start)}, {"end", position(diag.range.end)}}}, {"message", diag.message}, {"code", diag.code}});
    lsp_->request("textDocument/codeAction",
                  {{"textDocument", textDocument(*d)}, {"range", {{"start", position(range.start)}, {"end", position(range.end)}}}, {"context", {{"diagnostics", diags}}}},
                  [this](const Json& result, const Json*) {
                      actions_ = result.is_array() ? result : Json::array();
                      if (actions_.empty()) {
                          status_ = tr("No quick fixes here.");
                          statusTime_ = time_;
                          return;
                      }
                      actionsOpen_ = true;
                  });
}

void CodeEditor::requestFormat() {
    OpenDoc* d = active();
    if (!d || !lsp_ || !lsp_->ready() || !d->doc->isCSharp()) return;
    fs::path file = d->doc->path();
    int version = d->doc->version();
    lsp_->request("textDocument/formatting", {{"textDocument", textDocument(*d)}, {"options", {{"tabSize", tabSize_}, {"insertSpaces", true}}}},
                  [this, file, version](const Json& result, const Json*) {
                      OpenDoc* doc = find(file);
                      if (!doc || doc->doc->version() != version) return;
                      applyTextEdits(*doc, result, false);
                  });
}

void CodeEditor::beginRename() {
    OpenDoc* d = active();
    if (!d || !lsp_ || !lsp_->ready()) return;
    renameAt_ = d->view.cursor;
    lsp_->request("textDocument/prepareRename", {{"textDocument", textDocument(*d)}, {"position", position(d->view.cursor)}}, [this](const Json& result, const Json*) {
        if (!result.is_object()) {
            status_ = tr("This cannot be renamed.");
            statusTime_ = time_;
            return;
        }
        std::string placeholder = result.value("placeholder", "");
        std::strncpy(renameBuffer_, placeholder.c_str(), sizeof(renameBuffer_) - 1);
        renameBuffer_[sizeof(renameBuffer_) - 1] = 0;
        renameOpen_ = true;
    });
}

void CodeEditor::requestHighlights(OpenDoc& d) {
    d.highlightAt = d.view.cursor;
    d.highlightVersion = d.doc->version();
    if (!lsp_ || !lsp_->ready() || !d.sentOpen) return;
    fs::path file = d.doc->path();
    int version = d.doc->version();
    lsp_->request("textDocument/documentHighlight", {{"textDocument", textDocument(d)}, {"position", position(d.view.cursor)}},
                  [this, file, version](const Json& result, const Json*) {
                      OpenDoc* doc = find(file);
                      if (!doc || doc->doc->version() != version) return;
                      doc->highlights.clear();
                      if (result.is_array())
                          for (const Json& h : result) doc->highlights.push_back(toRange(at(h, "range")));
                  });
}

void CodeEditor::gotoProblem(int direction) {
    OpenDoc* d = active();
    if (!d || d->doc->diagnostics.empty()) return;
    std::vector<const Diagnostic*> list;
    for (const Diagnostic& diag : d->doc->diagnostics)
        if (diag.severity <= 3) list.push_back(&diag);
    if (list.empty()) return;
    std::sort(list.begin(), list.end(), [](const Diagnostic* a, const Diagnostic* b) { return a->range.start < b->range.start; });
    const Diagnostic* target = nullptr;
    if (direction > 0) {
        for (const Diagnostic* diag : list)
            if (diag->range.start > d->view.cursor) {
                target = diag;
                break;
            }
        if (!target) target = list.front();
    } else {
        for (auto it = list.rbegin(); it != list.rend(); ++it)
            if ((*it)->range.start < d->view.cursor) {
                target = *it;
                break;
            }
        if (!target) target = list.back();
    }
    setCursor(*d, d->doc->clamp(target->range.start), false);
    d->view.centerCursor = true;
    // show its message right away
    hover_ = Hover{};
    hover_.visible = true;
    hover_.diagnosticCopies = {*target};
    hover_.range = target->range;
    hover_.requestedAt = target->range.start;
    hover_.since = time_;
    hover_.screen = ImVec2(-1, -1);  // placed at the caret
}

}  // namespace me::editor

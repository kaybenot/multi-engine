// Version control module (editor only): git status / commit, history graph, branches,
// remote (GitHub), git badges in the content browser and the branch in the status bar.
#include <algorithm>
#include <cfloat>
#include <cstring>
#include <format>

#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/Git.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

ImVec4 changeColor(char code) {
    switch (code) {
        case 'A': return {0.45f, 0.9f, 0.45f, 1};
        case '?': return {0.45f, 0.9f, 0.45f, 1};
        case 'D': return {1.0f, 0.45f, 0.4f, 1};
        case 'R': return {0.5f, 0.75f, 1.0f, 1};
        case 'U': return {1.0f, 0.3f, 0.3f, 1};
        default: return {1.0f, 0.8f, 0.35f, 1};
    }
}

const char* changeLabel(char code) {
    switch (code) {
        case 'A': return tr("added");
        case '?': return tr("new");
        case 'D': return tr("deleted");
        case 'R': return tr("renamed");
        case 'U': return tr("conflict");
        default: return tr("modified");
    }
}

ImFont* monoFont() {
    ImGuiIO& io = ImGui::GetIO();
    return io.Fonts->Fonts.Size > 1 ? io.Fonts->Fonts[1] : nullptr;
}

// The lanes of the history graph: colors that tell them apart on the theme.
ImU32 laneColor(size_t column) { return ui::seriesColor(static_cast<int>(column / 2)); }

class VersionControlModule final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        git_.open(context.project().root);
    }
    void detach() override { git_.close(); }

    void update(float dt) override {
        git_.update();  // results of finished commands
        timer_ += dt;
        if (timer_ > 10.0f) {  // files also change outside the editor
            timer_ = 0;
            git_.refresh();
        }
    }
    void onEvent(EditorEvent event) override {
        if (event != EditorEvent::SceneOpened) git_.refresh();
    }

    void windows(std::vector<WindowEntry>& out) const override {
        out.push_back({"Git", tr("General"), tr("Version control"), "Ctrl+0", true});
    }
    void drawWindows() override {
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_0)) context_->windowOpen("Git", true) = true;
        bool& open = context_->windowOpen("Git", true);
        if (open) drawPanel(open);
    }

    std::string statusText() const override {
        const GitState& g = git_.state();
        if (!g.isRepo) return {};
        std::string text = "git: " + g.branch;
        if (!g.changes.empty()) text += std::format(" *{}", g.changes.size());
        if (g.ahead) text += std::format(" ^{}", g.ahead);
        if (g.behind) text += std::format(" v{}", g.behind);
        return text;
    }

    char fileBadge(const fs::path& file, ImU32& color, const char*& tooltip) const override {
        char st = git_.statusOf(file);
        if (!st) return 0;
        ImVec4 c = changeColor(st);
        color = ImGui::ColorConvertFloat4ToU32(c);
        tooltip = st == '?' || st == 'A' ? tr("git: new file") : tr("git: changed since the last commit");
        return st == '?' ? 'A' : st;
    }

    // Tools for AI assistants (MCP): status, diff, history, commit, push / pull.
    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "git_status",
            .title = "Git status",
            .description = "Git state of the game project: branch, upstream, commits ahead / behind, remote, and the changed files "
                           "(code: M modified, A added, D deleted, R renamed, ? new, U conflict).",
            .readOnly = true,
            .handler =
                [this](const ToolArgs&, ToolCall&) {
                    const GitState& g = git_.state();
                    if (!g.available) throw ToolError("git is not installed on this computer (or not on PATH).");
                    if (!g.isRepo) return ToolResult::json({{"repository", false}, {"hint", "The project is not a git repository (the Version control window can create one)."}});
                    nlohmann::json changes = nlohmann::json::array();
                    for (const GitChange& c : g.changes) changes.push_back({{"path", c.path}, {"code", std::string(1, c.code())}, {"staged", c.index != ' ' && c.index != '?'}});
                    return ToolResult::json({{"repository", true},
                                             {"branch", g.branch},
                                             {"upstream", g.upstream},
                                             {"ahead", g.ahead},
                                             {"behind", g.behind},
                                             {"remote", g.remoteUrl},
                                             {"branches", g.branches},
                                             {"changes", std::move(changes)},
                                             {"busy", git_.busy()}});
                },
        });
        tools.add({
            .name = "git_diff",
            .title = "Git diff",
            .description = "The uncommitted changes of the project as a unified diff (or of one file / folder). Scenes and prefabs are JSON, so their diffs are readable too.",
            .input = ToolSchema()
                         .string("path", "Only this file or folder (relative to the project)")
                         .boolean("staged", "The staged changes instead of the working tree")
                         .string("commit", "Show this commit (hash) instead"),
            .thread = ToolThread::Worker,
            .readOnly = true,
            .handler =
                [root = context_->project().root](const ToolArgs& args, ToolCall&) {
                    std::string cmd = "git -C " + GitClient::quote(pathToUtf8(root)) + " --no-pager ";
                    if (args.has("commit")) cmd += "show --stat --patch --no-color " + GitClient::quote(args.string("commit"));
                    else cmd += std::string("diff --no-color") + (args.boolean("staged", false) ? " --cached" : "");
                    if (args.has("path")) cmd += " -- " + GitClient::quote(args.string("path"));
                    std::string out;
                    const int rc = GitClient::exec(cmd, out);
                    if (rc != 0) throw ToolError(out.empty() ? "git failed" : out);
                    if (out.size() > 200000) out = out.substr(0, 200000) + "\n... (cut: ask for one path)";
                    return ToolResult::text(out.empty() ? "No changes." : out);
                },
        });
        tools.add({
            .name = "git_log",
            .title = "Git history",
            .description = "Recent commits of the project: hash, date, author, refs and subject.",
            .input = ToolSchema().integer("count", "How many (default 20)").string("path", "Only commits touching this path"),
            .thread = ToolThread::Worker,
            .readOnly = true,
            .handler =
                [root = context_->project().root](const ToolArgs& args, ToolCall&) {
                    const int64_t count = std::clamp<int64_t>(args.integer("count", 20), 1, 500);
                    std::string cmd = "git -C " + GitClient::quote(pathToUtf8(root)) + " --no-pager log --no-color --date=short -n " + std::to_string(count) +
                                      " \"--format=%h %ad %an%d: %s\"";
                    if (args.has("path")) cmd += " -- " + GitClient::quote(args.string("path"));
                    std::string out;
                    if (GitClient::exec(cmd, out) != 0) throw ToolError(out.empty() ? "git failed" : out);
                    return ToolResult::text(out.empty() ? "No commits yet." : out);
                },
        });
        tools.add({
            .name = "git_commit",
            .title = "Git commit",
            .description = "Commits changes of the project (all of them, or the given paths) with a message, after saving the open "
                           "scene; optionally pushes. Ask the user before committing unless they asked for it.",
            .input = ToolSchema()
                         .string("message", "Commit message", true)
                         .stringArray("paths", "Only these files / folders (relative to the project); default: everything changed")
                         .boolean("push", "Push afterwards (default false)"),
            .destructive = true,
            .timeoutSeconds = 300,
            .handler =
                [this](const ToolArgs& args, ToolCall& call) {
                    const GitState& g = git_.state();
                    if (!g.isRepo) throw ToolError("The project is not a git repository.");
                    const std::string message = args.string("message");
                    if (message.empty()) throw ToolError("The message is empty.");
                    if (context_->sceneDirty() && !context_->saveScene()) throw ToolError("The open scene could not be saved first.");
                    std::vector<std::vector<std::string>> steps;
                    const auto paths = args.strings("paths");
                    if (paths.empty()) {
                        steps.push_back({"add", "-A"});
                    } else {
                        std::vector<std::string> add = {"add", "-A", "--"};
                        add.insert(add.end(), paths.begin(), paths.end());
                        steps.push_back(std::move(add));
                    }
                    steps.push_back({"commit", "-q", "-F", pathToUtf8(git_.writeTemp("COMMIT_MESSAGE", message))});
                    if (args.boolean("push", false)) {
                        if (g.upstream.empty()) steps.push_back({"push", "-u", "origin", g.branch});
                        else steps.push_back({"push"});
                    }
                    ToolReply reply = call.defer();
                    git_.runSequence(std::move(steps), "commit", [reply](bool ok, const std::string& output) {
                        if (ok) reply.finish(ToolResult::text("Committed." + (output.empty() ? std::string() : "\n" + output)));
                        else reply.finish(ToolResult::error("git failed:\n" + output));
                    });
                    return ToolResult{};
                },
        });
        auto remoteTool = [this](const char* name, const char* title, const char* description, std::vector<std::string> args) {
            return ToolDesc{
                .name = name,
                .title = title,
                .description = description,
                .destructive = true,
                .timeoutSeconds = 300,
                .handler =
                    [this, args](const ToolArgs&, ToolCall& call) {
                        if (!git_.state().isRepo) throw ToolError("The project is not a git repository.");
                        std::vector<std::string> a = args;
                        if (a[0] == "push" && git_.state().upstream.empty()) a = {"push", "-u", "origin", git_.state().branch};
                        ToolReply reply = call.defer();
                        const std::string label = a[0];
                        git_.run(std::move(a), label, [this, reply, label](bool ok, const std::string& output) {
                            if (!ok) {
                                reply.finish(ToolResult::error("git failed:\n" + output));
                                return;
                            }
                            if (label == "pull" && !context_->sceneDirty()) context_->reloadScene();  // the scene file may have changed
                            reply.finish(ToolResult::text(output.empty() ? std::string("Done.") : output));
                        });
                        return ToolResult{};
                    },
            };
        };
        tools.add(remoteTool("git_push", "Git push", "Pushes the current branch to origin (sets the upstream the first time).", {"push"}));
        tools.add(remoteTool("git_pull", "Git pull", "Pulls the current branch (fast-forward only). The editor reloads the open scene if it changed.", {"pull", "--ff-only"}));
    }

private:
    void commitChanges(bool push);
    void pushCurrentBranch();
    void drawPanel(bool& open);
    void drawGitChanges();
    void drawGitHistory();
    void drawGitBranches();
    void drawGitRemote();

    GitClient git_;
    float timer_ = 0;
    char commitMessage_[2048] = {};
    std::vector<std::string> unchecked_;  // changed files left out of the next commit (repo-relative)
    int selectedCommit_ = -1;
    std::string commitDetails_;
    char newBranch_[96] = {};
    char remoteUrl_[512] = {};
    char githubName_[96] = {};
    bool githubPrivate_ = true;
    bool ghAvailable_ = false;
    bool ghChecked_ = false;
};

}  // namespace

// ============================================================================ actions

void VersionControlModule::commitChanges(bool push) {
    const GitState& g = git_.state();
    std::vector<std::string> files;
    for (const GitChange& c : g.changes)
        if (std::find(unchecked_.begin(), unchecked_.end(), c.path) == unchecked_.end()) files.push_back(c.path);
    if (files.empty() || commitMessage_[0] == 0) return;
    if (context_->sceneDirty()) context_->saveScene();  // what you see is what gets committed

    fs::path message = git_.writeTemp("COMMIT_MESSAGE", commitMessage_);
    std::vector<std::vector<std::string>> steps;
    steps.push_back({"reset", "-q"});  // only the selected files
    if (files.size() == g.changes.size()) {
        steps.push_back({"add", "-A"});
    } else {
        // in chunks: the Windows command line is limited to ~32k characters
        for (size_t i = 0; i < files.size(); i += 100) {
            std::vector<std::string> add = {"add", "-A", "--"};
            for (size_t k = i; k < std::min(files.size(), i + 100); ++k) add.push_back(files[k]);
            steps.push_back(std::move(add));
        }
    }
    steps.push_back({"commit", "-q", "-F", pathToUtf8(message)});
    git_.runSequence(std::move(steps), "commit", [this, push](bool ok, const std::string&) {
        if (!ok) return;
        logInfo("{}", tr("Changes committed."));
        commitMessage_[0] = 0;
        unchecked_.clear();
        if (push) pushCurrentBranch();
    });
}

void VersionControlModule::pushCurrentBranch() {
    const GitState& g = git_.state();
    if (g.remoteUrl.empty()) {
        logWarn("{}", tr("No remote repository: set its URL in Version control > Remote."));
        return;
    }
    if (g.upstream.empty()) git_.run({"push", "-u", "origin", g.branch}, "push");
    else git_.run({"push"}, "push");
}

// ============================================================================ panel

void VersionControlModule::drawPanel(bool& open) {
    ImGui::SetNextWindowSize(ImVec2(480, 640), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Version control", "Git").c_str(), &open)) {
        ImGui::End();
        return;
    }
    context_->undo().bindNone();  // git: commits, pulls and switches are git's own history
    const GitState& g = git_.state();
    if (!g.available) {
        ImGui::TextWrapped("%s", tr("Git was not found. Install Git for Windows (git-scm.com) and restart the editor."));
        ImGui::End();
        return;
    }
    if (!g.isRepo) {
        ImGui::TextWrapped("%s", tr("This project is not under version control yet."));
        ::me::editor::ui::hint(tr("A git repository keeps the history of every change and lets you share the project (GitHub, GitLab, ...)."));
        ImGui::BeginDisabled(git_.busy());
        if (ui::button(tr("Create git repository"))) initRepository(git_, context_->project().root, context_->engineDir(), true);
        ImGui::EndDisabled();
        ImGui::End();
        return;
    }

    // header: branch, sync state, remote actions
    ImGui::TextColored(ui::colorVec(ui::Role::Accent), "%s", g.branch.c_str());
    ImGui::SameLine();
    if (!g.upstream.empty()) ImGui::TextDisabled("-> %s  ^%d v%d", g.upstream.c_str(), g.ahead, g.behind);
    else ImGui::TextDisabled("%s", g.remoteUrl.empty() ? tr("(local only)") : tr("(not pushed yet)"));
    if (g.top != context_->project().root && !g.top.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Warn));
        ImGui::TextWrapped("%s", trf("The repository is {} (above the project).", pathToUtf8(g.top)).c_str());
        ImGui::PopStyleColor();
    }

    const bool busy = git_.busy();
    ImGui::BeginDisabled(busy);
    if (ui::button(tr("Refresh"))) git_.refresh();
    ImGui::SameLine();
    ImGui::BeginDisabled(g.remoteUrl.empty());
    if (ui::button(tr("Fetch"))) git_.run({"fetch", "--prune"}, "fetch");
    ImGui::SameLine();
    if (ui::button(tr("Pull"))) git_.run({"pull", "--ff-only"}, "pull", [this](bool ok, const std::string&) {
        if (!ok) return;
        context_->refreshAssets();
        if (!context_->sceneDirty()) context_->reloadScene();
    });
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Download and apply commits from the remote (fast-forward only)."));
    ImGui::SameLine();
    if (ui::button(g.ahead ? trf("Push ({})", g.ahead).c_str() : tr("Push"))) pushCurrentBranch();
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (busy) {
        ImGui::SameLine();
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "git %s...", git_.currentLabel().c_str());
    }

    if (ImGui::BeginTabBar("git")) {
        if (ImGui::BeginTabItem((trf("Changes ({})", g.changes.size()) + "###changes").c_str())) {
            drawGitChanges();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem((std::string(tr("History")) + "###history").c_str())) {
            drawGitHistory();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem((std::string(tr("Branches")) + "###branches").c_str())) {
            drawGitBranches();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem((std::string(tr("Remote")) + "###remote").c_str())) {
            drawGitRemote();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

void VersionControlModule::drawGitChanges() {
    const GitState& g = git_.state();
    if (context_->sceneDirty())
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The scene has unsaved changes (they are saved when you commit)."));

    // commit message + buttons
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextMultiline("##message", commitMessage_, sizeof(commitMessage_), ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 3.5f));
    if (commitMessage_[0] == 0) {
        ImVec2 p = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + 6, p.y + 4), ui::color(ui::Role::TextDim), tr("Commit message (what changed and why)"));
    }
    size_t selected = 0;
    for (const GitChange& c : g.changes)
        if (std::find(unchecked_.begin(), unchecked_.end(), c.path) == unchecked_.end()) ++selected;
    const bool canCommit = selected > 0 && commitMessage_[0] != 0 && !git_.busy();
    ImGui::BeginDisabled(!canCommit);
    if (ui::button(trf("Commit ({})", selected).c_str())) commitChanges(false);
    ImGui::SameLine();
    ImGui::BeginDisabled(g.remoteUrl.empty());
    if (ui::button(tr("Commit and push"))) commitChanges(true);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (g.changes.empty()) {
        ImGui::TextDisabled("%s", tr("No changes since the last commit."));
        return;
    }
    ImGui::SameLine();
    if (ui::smallButton(tr("all"))) unchecked_.clear();
    ImGui::SameLine();
    if (ui::smallButton(tr("none"))) {
        unchecked_.clear();
        for (const GitChange& c : g.changes) unchecked_.push_back(c.path);
    }

    if (ImGui::BeginChild("changes", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(g.changes.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const GitChange& c = g.changes[i];
                ImGui::PushID(i);
                auto it = std::find(unchecked_.begin(), unchecked_.end(), c.path);
                bool checked = it == unchecked_.end();
                if (ImGui::Checkbox("##on", &checked)) {
                    if (checked) unchecked_.erase(it);
                    else unchecked_.push_back(c.path);
                }
                ImGui::SameLine();
                ImGui::TextColored(changeColor(c.code()), "%c", c.code() == '?' ? 'A' : c.code());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", changeLabel(c.code()));
                ImGui::SameLine();
                ImGui::Selectable(c.path.c_str());
                fs::path abs = g.top / pathFromUtf8(c.path);
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) context_->openFile(abs);
                if (ImGui::BeginPopupContextItem("ctx")) {
                    if (ImGui::MenuItem(tr("Open"))) context_->openFile(abs);
                    if (ImGui::MenuItem(tr("Show in Explorer"))) revealInFileManager(abs);
                    ImGui::Separator();
                    // The committed version comes back and the current one goes nowhere (git has no trash): a second click is asked for.
                    bool discard = false;
                    if (c.code() != '?' && c.code() != 'A' && ImGui::BeginMenu(tr("Discard changes"))) {
                        discard = ImGui::MenuItem(tr("Discard: this cannot be undone"));
                        ImGui::EndMenu();
                    }
                    if (discard) {
                        std::string path = c.path;
                        git_.run({"restore", "--staged", "--worktree", "--", path}, "restore", [this](bool ok, const std::string&) {
                            if (!ok) return;
                            context_->refreshAssets();
                            if (!context_->sceneDirty()) context_->reloadScene();
                        });
                    }
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
}

void VersionControlModule::drawGitHistory() {
    const GitState& g = git_.state();
    if (g.log.empty()) {
        ImGui::TextDisabled("%s", tr("No commits yet."));
        return;
    }
    const float detailsHeight = selectedCommit_ >= 0 ? ImGui::GetContentRegionAvail().y * 0.4f : 0.0f;
    if (ImGui::BeginChild("log", ImVec2(0, -detailsHeight), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
        ImFont* mono = monoFont();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(g.log.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const GitLogLine& line = g.log[i];
                ImGui::PushID(i);
                // graph: one colored character per lane
                if (mono) ImGui::PushFont(mono, 0.0f);
                ImVec2 start = ImGui::GetCursorScreenPos();
                float cw = ImGui::CalcTextSize("M").x;
                ImDrawList* draw = ImGui::GetWindowDrawList();
                for (size_t k = 0; k < line.graph.size(); ++k) {
                    char ch = line.graph[k];
                    if (ch == ' ') continue;
                    char text[2] = {ch == '*' ? 'o' : ch, 0};
                    draw->AddText(ImVec2(start.x + cw * static_cast<float>(k), start.y), ch == '*' ? ui::color(ui::Role::Text) : laneColor(k), text);
                }
                float graphWidth = cw * static_cast<float>(std::max<size_t>(line.graph.size(), 2) + 1);
                if (mono) ImGui::PopFont();
                ImGui::Dummy(ImVec2(graphWidth, ImGui::GetTextLineHeight()));
                if (!line.hash.empty()) {
                    ImGui::SameLine(0, 0);
                    std::string label = line.subject + "##c";
                    if (ImGui::Selectable(label.c_str(), selectedCommit_ == i, ImGuiSelectableFlags_AllowOverlap,
                                          ImVec2(std::max(200.0f, ImGui::CalcTextSize(line.subject.c_str()).x), 0))) {
                        selectedCommit_ = i;
                        commitDetails_.clear();
                        git_.run({"show", "--stat", "--format=%H%n%an <%ae>%n%ad%n%n%B", "--date=format:%Y-%m-%d %H:%M", line.hash}, "show",
                                 [this](bool ok, const std::string& out) {
                                     if (ok) commitDetails_ = out;
                                 });
                    }
                    if (!line.refs.empty()) {
                        ImGui::SameLine();
                        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "[%s]", line.refs.c_str());
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s  %s  %s", line.author.c_str(), line.date.c_str(), line.hash.c_str());
                    if (ImGui::BeginPopupContextItem("ctx")) {
                        if (ImGui::MenuItem(tr("Copy hash"))) ImGui::SetClipboardText(line.hash.c_str());
                        ImGui::EndPopup();
                    }
                }
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
    if (selectedCommit_ >= 0) {
        if (ImGui::BeginChild("details", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
            if (ImFont* mono = monoFont()) ImGui::PushFont(mono, 0.0f);
            ImGui::TextUnformatted(commitDetails_.empty() ? "..." : commitDetails_.c_str());
            if (monoFont()) ImGui::PopFont();
        }
        ImGui::EndChild();
    }
}

void VersionControlModule::drawGitBranches() {
    const GitState& g = git_.state();
    ImGui::BeginDisabled(git_.busy());
    ImGui::SetNextItemWidth(200);
    bool enter = ImGui::InputTextWithHint("##new", tr("new branch name"), newBranch_, sizeof(newBranch_), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ui::button(tr("Create and switch")) || enter) && newBranch_[0]) {
        git_.run({"switch", "-c", newBranch_}, "switch");
        newBranch_[0] = 0;
    }
    ImGui::EndDisabled();
    if (!g.changes.empty()) ::me::editor::ui::hint(tr("Uncommitted changes go with you to the other branch (if they do not conflict)."));
    ImGui::Separator();
    for (const std::string& b : g.branches) {
        ImGui::PushID(b.c_str());
        const bool current = b == g.branch;
        if (current) ImGui::TextColored(ui::colorVec(ui::Role::Accent), "* %s", b.c_str());
        else ImGui::Text("  %s", b.c_str());
        if (!current) {
            ImGui::SameLine();
            ImGui::BeginDisabled(git_.busy());
            if (ui::smallButton(tr("Switch"))) {
                if (context_->sceneDirty()) context_->saveScene();
                git_.run({"switch", b}, "switch", [this](bool ok, const std::string&) {
                    if (!ok) return;
                    context_->refreshAssets();
                    context_->reloadScene();  // the scene may differ on this branch
                });
            }
            ImGui::SameLine();
            if (ui::smallButton(tr("Merge into current"))) git_.run({"merge", "--no-edit", b}, "merge", [this](bool ok, const std::string&) {
                if (ok) context_->refreshAssets();
                else logWarn("{}", tr("Merge stopped (conflicts?). Resolve them in your code editor, then commit."));
            });
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
}

void VersionControlModule::drawGitRemote() {
    const GitState& g = git_.state();
    ImGui::TextUnformatted(tr("Remote repository (origin)"));
    if (remoteUrl_[0] == 0 && !g.remoteUrl.empty()) std::strncpy(remoteUrl_, g.remoteUrl.c_str(), sizeof(remoteUrl_) - 1);
    ImGui::SetNextItemWidth(-90);
    ImGui::InputTextWithHint("##url", "https://github.com/user/repo.git", remoteUrl_, sizeof(remoteUrl_));
    ImGui::SameLine();
    ImGui::BeginDisabled(git_.busy() || remoteUrl_[0] == 0 || g.remoteUrl == remoteUrl_);
    if (ui::button(tr("Save"), ui::Icon::None, nullptr, false, -1.0f)) {
        if (g.remoteUrl.empty()) git_.run({"remote", "add", "origin", remoteUrl_}, "remote");
        else git_.run({"remote", "set-url", "origin", remoteUrl_}, "remote");
    }
    ImGui::EndDisabled();
    ::me::editor::ui::hint(tr("Sign-in is handled by git (Git Credential Manager opens a browser window the first time)."));

    // GitHub CLI: create the repository on GitHub and push, in one step
    ImGui::SeparatorText("GitHub");
    if (!ghChecked_) {
        std::string out;
        ghAvailable_ = GitClient::exec("gh --version", out) == 0;
        ghChecked_ = true;
    }
    if (!ghAvailable_) {
        ImGui::TextWrapped("%s", tr("Install GitHub CLI (cli.github.com) and run \"gh auth login\" once to publish projects to GitHub from here. Or create an empty repository on github.com and paste its URL above."));
        return;
    }
    if (!g.remoteUrl.empty()) {
        ::me::editor::ui::hint(tr("This project already has a remote repository."));
        return;
    }
    if (githubName_[0] == 0) std::strncpy(githubName_, context_->project().name.c_str(), sizeof(githubName_) - 1);
    ImGui::SetNextItemWidth(220);
    ImGui::InputText(tr("Repository name"), githubName_, sizeof(githubName_));
    ImGui::Checkbox(tr("Private"), &githubPrivate_);
    ImGui::BeginDisabled(git_.busy() || !g.hasCommits || githubName_[0] == 0);
    if (ui::button(tr("Publish to GitHub"))) {
        // gh runs outside the git queue; it pushes the current branch as well
        std::string cmd = std::string("gh repo create ") + GitClient::quote(githubName_) + (githubPrivate_ ? " --private" : " --public") +
                          " --source " + quoted(context_->project().root) + " --remote origin --push";
        git_.runProgram(cmd, "GitHub", [](bool ok, const std::string& out) {
            if (!ok && out.empty()) logError("GitHub: {}", tr("failed - is \"gh auth login\" done?"));
        });
    }
    ImGui::EndDisabled();
    if (!g.hasCommits) ImGui::TextDisabled("%s", tr("Commit something first."));
}

std::unique_ptr<EditorPackage> createVersionControlEditor() { return std::make_unique<VersionControlModule>(); }

}  // namespace me::editor

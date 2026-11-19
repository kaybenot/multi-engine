// Editor part of the Database module:
//
//   Project Settings > Database   where the data is: a profile for play mode ("editor") and one for
//                                 the dedicated server of game builds ("build"), with a Test button
//   Window > Database (Ctrl+9)    a small database client: tables, rows page by page, editing and
//                                 deleting records, and a SQL console
//
// All database work happens in C# (EditorContext::databaseRequest, a JSON request and answer) on
// a worker thread, so a slow or unreachable server never freezes the editor.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Widgets.h"
#include "me/runtime/ProjectSettings.h"

namespace me::editor {
namespace {

using nlohmann::json;
constexpr const char* kModuleId = "me.database";
constexpr int kPageSize = 100;

struct Provider {
    const char* id;
    const char* label;
    const char* example;
};
constexpr Provider kProviders[] = {
    {"sqlite", "SQLite (a file, no server)", "Data Source=Saved/Database/editor.db"},
    {"postgres", "PostgreSQL", "Host=localhost;Port=5432;Database=game;Username=game;Password=${GAME_DB_PASSWORD}"},
    {"mysql", "MySQL / MariaDB", "Server=localhost;Port=3306;Database=game;User ID=game;Password=${GAME_DB_PASSWORD}"},
};

int providerIndex(const std::string& id) {
    for (int i = 0; i < 3; ++i)
        if (id == kProviders[i].id) return i;
    return 0;
}

std::string text(const json& j, const char* key, const std::string& fallback = {}) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : fallback;
}

// A cell as one line of text.
std::string cellText(const json& value, const std::string& column, size_t maxLength = 120) {
    if (value.is_null()) return "NULL";
    std::string s;
    if (column == "_saved" && value.is_number_integer()) {
        std::time_t t = static_cast<std::time_t>(value.get<int64_t>() / 1000);
        char buffer[32];
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &tm);
        return buffer;
    }
    s = value.is_string() ? value.get<std::string>() : value.dump();
    std::replace(s.begin(), s.end(), '\n', ' ');
    std::replace(s.begin(), s.end(), '\r', ' ');
    if (s.size() > maxLength) s = s.substr(0, maxLength) + "...";
    return s;
}

// The value of a cell for editing: records' JSON pretty printed.
std::string editText(const json& value, const std::string& column) {
    if (value.is_null()) return {};
    if (value.is_string()) {
        const std::string& s = value.get_ref<const std::string&>();
        if (column == "_data") {
            try {
                return json::parse(s).dump(2);
            } catch (const json::exception&) {
            }
        }
        return s;
    }
    return value.dump();
}

// Text field backed by a growable buffer.
struct TextBuffer {
    std::vector<char> data = std::vector<char>(256, '\0');
    void set(const std::string& s) {
        data.assign(s.begin(), s.end());
        data.resize(std::max<size_t>(s.size() + 4096, 256), '\0');
    }
    std::string str() const { return std::string(data.data()); }
    void grow() {
        if (std::strlen(data.data()) + 1024 > data.size()) data.resize(data.size() * 2, '\0');
    }
    bool input(const char* label, ImGuiInputTextFlags flags = 0) {
        grow();
        return ImGui::InputText(label, data.data(), data.size(), flags);
    }
    bool multiline(const char* label, ImVec2 size, ImGuiInputTextFlags flags = 0) {
        grow();
        return ImGui::InputTextMultiline(label, data.data(), data.size(), size, flags);
    }
};

class DatabaseEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        const json& s = context.packageSettings(kModuleId);
        custom_ = s.value("useCustom", false);
        customProvider_ = s.value("customProvider", std::string("postgres"));
        customConnection_.set(s.value("customConnection", std::string()));
        customReadOnly_ = s.value("customReadOnly", true);
        sql_.set("SELECT * FROM ");
    }

    void detach() override {
        if (worker_.joinable()) worker_.join();
    }

    void onProjectSettingsChanged() override { needRefresh_ = true; }
    void onPlayStopped() override { needRefresh_ = true; }

    void update(float dt) override {
        finishRequest();
        if (!context_->windowOpen("Database")) return;
        if (needRefresh_ && !busy_) {
            needRefresh_ = false;
            refresh();
        }
        if (live_ && context_->playSession() && !busy_ && editing_ < 0) {
            liveTimer_ += dt;
            if (liveTimer_ >= 1.0f) {
                liveTimer_ = 0;
                refresh();
            }
        }
    }

    void windows(std::vector<WindowEntry>& out) const override { out.push_back({"Database", tr("Data"), tr("Database"), "Ctrl+9"}); }
    void drawWindows() override {
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_9) && !ImGui::GetIO().WantTextInput) {
            context_->windowOpen("Database") = true;
            context_->focusWindow("Database");
        }
        bool& open = context_->windowOpen("Database");
        if (!open) return;
        ImGui::SetNextWindowSize(ImVec2(1100, 600), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(windowTitle("Database", "Database").c_str(), &open)) {
        context_->undo().bindNone();  // a live database: what is sent to it is not undone (queries, connection)
        drawWindow();
    }
        ImGui::End();
    }

    std::vector<std::string> settingsPages() const override { return {"Database"}; }

    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != "Database") return false;
        json& s = settings.section("Database");
        if (!s.is_object()) s = json::object();
        bool changed = false;
        ImGui::TextWrapped("%s", tr("Where the server keeps data between sessions (Db in C# server systems). Play mode uses the editor "
                                    "profile, the dedicated server of a game build the build profile. SQLite needs nothing installed: "
                                    "the database is one file. For a live game use PostgreSQL or MySQL / MariaDB; the game code stays the same."));
        changed |= drawProfile(s, "editor", tr("Play mode (editor)"), "Data Source=Saved/Database/editor.db");
        changed |= drawProfile(s, "build", tr("Game build (dedicated server)"), "Data Source=Saved/game.db");
        ::me::editor::ui::hint(tr("Relative SQLite paths: from the project (play mode) or from the server's folder (builds)."));
        ImGui::TextWrapped("%s", tr("Passwords do not belong in the project (it goes to git): write ${NAME} and set the environment variable NAME "
                                    "on the server. The server's command line (--db \"...\", --db-provider postgres) and the variables "
                                    "ME_DB_CONNECTION / ME_DB_PROVIDER override the build profile."));

        ImGui::SeparatorText(tr("Writing"));
        float flush = s.value("flushInterval", 0.5f);
        if (ui::sliderFloat(tr("Flush interval"), &flush, 0.0f, 5.0f, "%.2f s", 0.0f, 60.0f)) {
            s["flushInterval"] = flush;
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Saves are collected and written together this often (0 = at once). Longer: fewer, bigger writes. "
                                       "At most this much is lost if the server process is killed (a normal stop writes everything)."));
        float shutdown = s.value("shutdownTimeout", 10.0f);
        if (ui::sliderFloat(tr("Wait at shutdown"), &shutdown, 1.0f, 60.0f, "%.0f s", 0.1f, 600.0f)) {
            s["shutdownTimeout"] = shutdown;
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("How long a stopping server keeps trying an unreachable database. What is still unsaved then goes to "
                                       "Saved/Database/unsaved-*.json and is written at the next start."));
        return changed;
    }

    // Tools for AI assistants (MCP): the play mode database of the project (Project Settings >
    // Database, profile "editor"). All database work runs in C# on a worker thread.
    void registerTools(ToolRegistry& tools) override {
        EditorContext* context = context_;
        auto ask = [context](json request) {
            const json answer = json::parse(context->databaseRequest(request.dump()), nullptr, false);
            if (!answer.is_object()) throw ToolError("The database gave no answer.");
            if (!answer.value("ok", false)) throw ToolError(text(answer, "error", "The database request failed."));
            json out = answer;
            out.erase("ok");
            return ToolResult::json(out);
        };
        tools.add({
            .name = "db_tables",
            .title = "Database tables",
            .description = "The tables of the project's database (what play mode saves with Db / [Persistent] records in C#) with "
                           "their columns and row counts, and which database it is (SQLite file, PostgreSQL, MySQL).",
            .thread = ToolThread::Worker,
            .readOnly = true,
            .timeoutSeconds = 60,
            .handler =
                [ask](const ToolArgs&, ToolCall&) {
                    ToolResult info = ask({{"op", "info"}});
                    ToolResult tables = ask({{"op", "tables"}});
                    return ToolResult::json({{"database", info.structured}, {"tables", tables.structured.value("tables", json::array())}});
                },
        });
        tools.add({
            .name = "db_rows",
            .title = "Database rows",
            .description = "Rows of one table, page by page, optionally filtered (SQL WHERE condition) and sorted (ORDER BY).",
            .input = ToolSchema()
                         .string("table", "Table name", true)
                         .string("where", "SQL condition, e.g. \"Gold > 100\"")
                         .string("order", "SQL order, e.g. \"Gold DESC\"")
                         .integer("offset", "Skip this many rows (default 0)")
                         .integer("limit", "At most this many rows (default 50)"),
            .thread = ToolThread::Worker,
            .readOnly = true,
            .timeoutSeconds = 60,
            .handler =
                [ask](const ToolArgs& args, ToolCall&) {
                    return ask({{"op", "rows"},
                                {"table", args.string("table")},
                                {"where", args.string("where", "")},
                                {"order", args.string("order", "")},
                                {"offset", std::max<int64_t>(args.integer("offset", 0), 0)},
                                {"limit", std::clamp<int64_t>(args.integer("limit", 50), 1, 1000)}});
                },
        });
        tools.add({
            .name = "db_query",
            .title = "Database query (read-only)",
            .description = "Runs SQL against the project's database inside a transaction that is rolled back, so nothing changes "
                           "(SELECT and friends). Results: columns and up to 1000 rows.",
            .input = ToolSchema().string("sql", "The SQL", true),
            .thread = ToolThread::Worker,
            .readOnly = true,
            .timeoutSeconds = 120,
            .handler = [ask](const ToolArgs& args, ToolCall&) { return ask({{"op", "sql"}, {"text", args.string("sql")}, {"readOnly", true}}); },
        });
        tools.add({
            .name = "db_execute",
            .title = "Database execute",
            .description = "Runs SQL that changes the project's database (UPDATE, DELETE, CREATE, ...). The data is play mode / test "
                           "data under Saved/ unless the project points the editor profile at a real server: ask the user first.",
            .input = ToolSchema().string("sql", "The SQL", true),
            .thread = ToolThread::Worker,
            .destructive = true,
            .timeoutSeconds = 120,
            .handler = [ask](const ToolArgs& args, ToolCall&) { return ask({{"op", "sql"}, {"text", args.string("sql")}, {"readOnly", false}}); },
        });
    }

private:
    // ------------------------------------------------------------------ settings page

    bool drawProfile(json& section, const char* profile, const char* title, const char* sqliteDefault) {
        ImGui::PushID(profile);
        ImGui::SeparatorText(title);
        json& p = section[profile];
        if (!p.is_object()) p = json::object();
        bool changed = false;
        int index = providerIndex(p.value("provider", std::string("sqlite")));
        const char* labels[] = {tr(kProviders[0].label), tr(kProviders[1].label), tr(kProviders[2].label)};
        if (ImGui::Combo(tr("Database"), &index, labels, 3)) {
            p["provider"] = kProviders[index].id;
            if (index == 0) p["connection"] = sqliteDefault;
            else if (text(p, "connection").rfind("Data Source", 0) == 0) p["connection"] = kProviders[index].example;
            changed = true;
        }
        TextBuffer& buffer = profile[0] == 'e' ? editorConnection_ : buildConnection_;
        bool& typing = profile[0] == 'e' ? editorTyping_ : buildTyping_;
        std::string current = text(p, "connection", index == 0 ? sqliteDefault : "");
        if (!typing && buffer.str() != current) buffer.set(current);  // the file changed (git, another window)
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 160);
        if (buffer.input(tr("Connection"))) {
            p["connection"] = buffer.str();
            changed = true;
        }
        typing = ImGui::IsItemActive();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n\n%s", tr("Example:"), kProviders[index].example);
        ImGui::SameLine();
        if (ImGui::Button(tr("Test"))) {
            json request = {{"op", "test"}, {"provider", kProviders[index].id}, {"connection", buffer.str()}, {"profile", profile}};
            testResult_[profile] = tr("Connecting...");
            start("test:" + std::string(profile), request.dump());
        }
        if (auto it = testResult_.find(profile); it != testResult_.end())
            ImGui::TextWrapped("%s", it->second.c_str());
        ImGui::PopID();
        return changed;
    }

    // ------------------------------------------------------------------ requests (one at a time, on a worker)

    void start(std::string tag, std::string request) {
        if (busy_) {
            // waits for the worker; a newer request of the same kind replaces an older one
            auto same = std::find_if(queued_.begin(), queued_.end(), [&](const auto& q) { return q.first == tag; });
            if (same != queued_.end()) same->second = std::move(request);
            else queued_.emplace_back(std::move(tag), std::move(request));
            return;
        }
        if (worker_.joinable()) worker_.join();
        busy_ = true;
        worker_ = std::thread([this, tag = std::move(tag), request = std::move(request)] {
            std::string answer = context_->databaseRequest(request);
            std::lock_guard lock(mutex_);
            done_ = {tag, answer};
        });
    }

    void finishRequest() {
        std::optional<std::pair<std::string, std::string>> done;
        {
            std::lock_guard lock(mutex_);
            done.swap(done_);
        }
        if (!done) return;
        if (worker_.joinable()) worker_.join();
        busy_ = false;
        json answer;
        try {
            answer = json::parse(done->second);
        } catch (const json::exception& e) {
            answer = {{"ok", false}, {"error", e.what()}};
        }
        handle(done->first, answer);
        if (!queued_.empty()) {
            auto next = std::move(queued_.front());
            queued_.erase(queued_.begin());
            start(std::move(next.first), std::move(next.second));
        }
    }

    json base(const char* op) const {
        json r = {{"op", op}};
        if (custom_) {
            r["provider"] = customProvider_;
            r["connection"] = customConnection_.str();
        }
        return r;
    }

    bool readOnly() const { return custom_ && customReadOnly_; }

    void refresh() {
        start("info", base("info").dump());
        start("tables", base("tables").dump());
    }

    void loadRows() {
        if (table_.empty()) return;
        json r = base("rows");
        r["table"] = table_;
        r["offset"] = offset_;
        r["limit"] = kPageSize;
        r["where"] = where_.str();
        r["order"] = order_.str();
        start("rows", r.dump());
    }

    void handle(const std::string& tag, const json& answer) {
        const bool ok = answer.value("ok", false);
        const std::string error = text(answer, "error");
        if (tag.rfind("test:", 0) == 0) {
            testResult_[tag.substr(5)] = ok ? trf("Connected: {}", text(answer, "version")) : trf("Failed: {}", error);
            return;
        }
        if (tag == "info") {
            status_ = ok ? std::format("{}  ·  {}", text(answer, "version"), text(answer, "connection")) : error;
            statusOk_ = ok;
            return;
        }
        if (!ok) {
            message_ = error;
            messageOk_ = false;
            if (tag == "tables") tables_ = json::array();
            return;
        }
        if (tag == "tables") {
            tables_ = answer.value("tables", json::array());
            bool found = false;
            for (const json& t : tables_) found = found || text(t, "name") == table_;
            if (!found) {
                table_.clear();
                for (const json& t : tables_)
                    if (!t.value("engine", false)) {
                        table_ = text(t, "name");
                        break;
                    }
                offset_ = 0;
                editing_ = -1;
            }
            loadRows();
        } else if (tag == "rows") {
            rows_ = answer;
            if (editing_ >= static_cast<int>(rows_.value("rows", json::array()).size())) editing_ = -1;
        } else if (tag == "sql") {
            sqlResult_ = answer;
            needRefresh_ = !answer.value("readOnly", false);  // the SQL may have changed tables
        } else if (tag == "change") {
            message_ = trf("{} row(s) changed", answer.value("affected", 0));
            messageOk_ = true;
            editing_ = -1;
            needRefresh_ = true;
        }
    }

    // ------------------------------------------------------------------ window

    void drawWindow() {
        // ---- source
        ImGui::SetNextItemWidth(260);
        const char* sources[] = {tr("Project database (Project Settings)"), tr("Other connection...")};
        int source = custom_ ? 1 : 0;
        if (ImGui::Combo("##source", &source, sources, 2)) {
            custom_ = source == 1;
            remember();
            table_.clear();
            needRefresh_ = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Refresh"))) refresh();
        ImGui::SameLine();
        ImGui::Checkbox(tr("Live"), &live_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("In play mode: refresh every second (the server writes in the background)."));
        ImGui::SameLine();
        if (busy_) ImGui::TextDisabled("%s", tr("working..."));
        else ImGui::TextColored(statusOk_ ? ImVec4(0.55f, 0.8f, 0.55f, 1) : ImVec4(1, 0.45f, 0.4f, 1), "%s", status_.c_str());

        if (custom_) {
            ImGui::SetNextItemWidth(170);
            int index = providerIndex(customProvider_);
            const char* labels[] = {tr(kProviders[0].label), tr(kProviders[1].label), tr(kProviders[2].label)};
            if (ImGui::Combo("##provider", &index, labels, 3)) {
                customProvider_ = kProviders[index].id;
                remember();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(std::max(200.0f, ImGui::GetContentRegionAvail().x - 260));
            if (customConnection_.input("##connection", ImGuiInputTextFlags_EnterReturnsTrue)) {
                remember();
                refresh();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", tr("Connection string, e.g."), kProviders[index].example);
            ImGui::SameLine();
            if (ImGui::Button(tr("Connect"))) {
                remember();
                table_.clear();
                refresh();
            }
            ImGui::SameLine();
            if (ImGui::Checkbox(tr("Read only"), &customReadOnly_)) remember();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("No edits, and SQL runs in a transaction that is rolled back. Recommended for live servers."));
        }
        if (!message_.empty()) {
            ImGui::TextColored(messageOk_ ? ImVec4(0.55f, 0.8f, 0.55f, 1) : ImVec4(1, 0.45f, 0.4f, 1), "%s", message_.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) message_.clear();
        }
        ImGui::Separator();

        // ---- tables | data / SQL
        ImGui::BeginChild("##tables", ImVec2(230, 0), ImGuiChildFlags_ResizeX | ImGuiChildFlags_Borders);
        drawTables();
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##right");
        if (ImGui::BeginTabBar("##dbtabs")) {
            if (ImGui::BeginTabItem(tr("Data"))) {
                drawData();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(tr("SQL"))) {
                drawSql();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
    }

    void remember() {
        json& s = context_->packageSettings(kModuleId);
        s["useCustom"] = custom_;
        s["customProvider"] = customProvider_;
        s["customConnection"] = customConnection_.str();
        s["customReadOnly"] = customReadOnly_;
        context_->saveEditorSettings();
    }

    void drawTables() {
        if (!tables_.is_array() || tables_.empty()) {
            ImGui::TextWrapped("%s", tr("No tables yet. They are created the first time the server saves a record (Db.Save in a server system)."));
            return;
        }
        for (const json& t : tables_) {
            const std::string name = text(t, "name");
            const bool engine = t.value("engine", false);
            if (engine) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            std::string label = t.contains("rows") && t["rows"].is_number() ? std::format("{}  ({})", name, t["rows"].get<int64_t>()) : name;
            if (ImGui::Selectable((label + "##" + name).c_str(), name == table_)) {
                table_ = name;
                offset_ = 0;
                editing_ = -1;
                where_.set("");
                order_.set("");
                loadRows();
            }
            if (engine) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) {
                std::string tip = text(t, "type").empty() ? std::string(engine ? tr("Engine table (global values, record types)") : tr("Table"))
                                                          : trf("Records of {}", text(t, "type"));
                if (t.contains("indexed") && !t["indexed"].empty()) tip += "\n" + trf("Indexed: {}", t["indexed"].dump());
                ImGui::SetTooltip("%s", tip.c_str());
            }
        }
    }

    void drawData() {
        if (table_.empty()) {
            ImGui::TextDisabled("%s", tr("Select a table."));
            return;
        }
        // ---- filter, paging, table actions
        ImGui::SetNextItemWidth(260);
        bool apply = where_.input(tr("WHERE"), ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("SQL condition, e.g. \"Level\" > 10 (Enter applies)"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160);
        apply |= order_.input(tr("ORDER BY"), ImGuiInputTextFlags_EnterReturnsTrue);
        if (apply) {
            offset_ = 0;
            loadRows();
        }
        const int64_t total = rows_.value("total", int64_t(0));
        ImGui::SameLine();
        ImGui::BeginDisabled(offset_ == 0);
        if (ImGui::ArrowButton("##prev", ImGuiDir_Left)) {
            offset_ = std::max(0, offset_ - kPageSize);
            loadRows();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("%lld-%lld / %lld", static_cast<long long>(total ? offset_ + 1 : 0),
                    static_cast<long long>(std::min<int64_t>(offset_ + kPageSize, total)), static_cast<long long>(total));
        ImGui::SameLine();
        ImGui::BeginDisabled(offset_ + kPageSize >= total);
        if (ImGui::ArrowButton("##next", ImGuiDir_Right)) {
            offset_ += kPageSize;
            loadRows();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(readOnly());
        if (ImGui::Button(tr("Clear table..."))) ImGui::OpenPopup("##clear");
        ImGui::SameLine();
        if (ImGui::Button(tr("Drop table..."))) ImGui::OpenPopup("##drop");
        ImGui::EndDisabled();
        confirm("##clear", trf("Delete every row of {}?", table_), "clear");
        confirm("##drop", trf("Delete the table {} with all its rows? Records of a C# class get a new table the next time they are saved.", table_), "drop");

        // ---- rows
        const json& columns = rows_.value("columns", json::array());
        const json& rows = rows_.value("rows", json::array());
        const std::string key = text(rows_, "key");
        if (columns.empty()) {
            ImGui::TextDisabled("%s", busy_ ? tr("working...") : tr("No rows."));
            return;
        }
        const float editorHeight = editing_ >= 0 ? ImGui::GetContentRegionAvail().y * 0.45f : 0.0f;
        const int count = std::min<int>(static_cast<int>(columns.size()), 63);
        const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit;
        if (ImGui::BeginTable("##rows", count, flags, ImVec2(0, editing_ >= 0 ? -editorHeight : 0))) {
            ImGui::TableSetupScrollFreeze(1, 1);
            for (int c = 0; c < count; ++c) {
                const std::string name = columns[c].get<std::string>();
                ImGui::TableSetupColumn(name.c_str(), name == "_data" ? ImGuiTableColumnFlags_WidthFixed : 0, name == "_data" ? 420.0f : 0.0f);
            }
            ImGui::TableHeadersRow();
            for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
                const json& row = rows[r];
                ImGui::TableNextRow();
                for (int c = 0; c < count; ++c) {
                    ImGui::TableNextColumn();
                    const std::string column = columns[c].get<std::string>();
                    const std::string cell = cellText(row[c], column);
                    if (c == 0) {
                        ImGui::PushID(r);
                        if (ImGui::Selectable((cell + "##row").c_str(), editing_ == r, ImGuiSelectableFlags_SpanAllColumns)) beginEdit(r);
                        ImGui::PopID();
                    } else if (row[c].is_null()) {
                        ImGui::TextDisabled("NULL");
                    } else {
                        ImGui::TextUnformatted(cell.c_str());
                    }
                }
            }
            ImGui::EndTable();
        }
        if (editing_ >= 0 && editing_ < static_cast<int>(rows.size())) drawRowEditor(columns, rows[editing_], key);
    }

    void confirm(const char* popup, const std::string& question, const char* op) {
        if (!ImGui::BeginPopup(popup)) return;
        ImGui::TextUnformatted(question.c_str());
        if (ImGui::Button(tr("Yes, delete"))) {
            json r = base(op);
            r["table"] = table_;
            start("change", r.dump());
            if (std::strcmp(op, "drop") == 0) table_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void beginEdit(int row) {
        editing_ = row;
        const json& columns = rows_["columns"];
        const json& values = rows_["rows"][row];
        edits_.assign(columns.size(), {});
        for (size_t c = 0; c < columns.size(); ++c) edits_[c].set(editText(values[c], columns[c].get<std::string>()));
    }

    void drawRowEditor(const json& columns, const json& row, const std::string& key) {
        ImGui::SeparatorText(tr("Row"));
        int keyIndex = -1;
        for (size_t c = 0; c < columns.size(); ++c)
            if (columns[c] == key) keyIndex = static_cast<int>(c);
        const bool editable = !key.empty() && keyIndex >= 0 && !readOnly();
        if (key.empty()) ::me::editor::ui::hint(tr("This table has no single-column primary key: rows cannot be edited here (use SQL)."));
        ImGui::BeginChild("##edit", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()));
        for (size_t c = 0; c < columns.size() && c < edits_.size(); ++c) {
            const std::string column = columns[c].get<std::string>();
            ImGui::PushID(static_cast<int>(c));
            ImGui::TextUnformatted(column.c_str());
            ImGui::SameLine(160);
            ImGui::BeginDisabled(!editable || static_cast<int>(c) == keyIndex);
            if (column == "_data") {
                edits_[c].multiline("##v", ImVec2(-1, std::max(120.0f, ImGui::GetContentRegionAvail().y - 40)), ImGuiInputTextFlags_AllowTabInput);
            } else {
                ImGui::SetNextItemWidth(-1);
                edits_[c].input("##v");
                if (column == "_saved" && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", cellText(row[c], column).c_str());
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::BeginDisabled(!editable);
        if (ImGui::Button(tr("Save row"))) {
            json values = json::object();
            for (size_t c = 0; c < columns.size() && c < edits_.size(); ++c) {
                const std::string column = columns[c].get<std::string>();
                if (static_cast<int>(c) == keyIndex) continue;
                const std::string now = edits_[c].str();
                if (now == editText(row[c], column)) continue;  // unchanged
                values[column] = now.empty() && row[c].is_null() ? json(nullptr) : json(now);
            }
            if (!values.empty()) {
                json r = base("update");
                r["table"] = table_;
                r["keyValue"] = row[keyIndex];
                r["values"] = values;
                start("change", r.dump());
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Delete row"))) ImGui::OpenPopup("##deleteRow");
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Close"))) editing_ = -1;
        if (context_->playSession()) {
            ImGui::SameLine();
            ::me::editor::ui::hint(tr("A playing server overwrites the row when it saves the record again."));
        }
        if (ImGui::BeginPopup("##deleteRow")) {
            ImGui::TextUnformatted(tr("Delete this row?"));
            if (ImGui::Button(tr("Yes, delete"))) {
                json r = base("delete");
                r["table"] = table_;
                r["keyValue"] = row[keyIndex];
                start("change", r.dump());
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("Cancel"))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

    void drawSql() {
        const float height = std::max(80.0f, ImGui::GetContentRegionAvail().y * 0.3f);
        sql_.multiline("##sql", ImVec2(-1, height), ImGuiInputTextFlags_AllowTabInput);
        const bool ctrlEnter = ImGui::IsItemFocused() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Enter);
        if (ImGui::Button(tr("Run")) || ctrlEnter) {
            json r = base("sql");
            r["text"] = sql_.str();
            r["readOnly"] = readOnly();
            sqlResult_ = json::object();
            start("sql", r.dump());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", readOnly() ? tr("Ctrl+Enter runs it. Read only: changes are rolled back.") : tr("Ctrl+Enter runs it."));
        if (sqlResult_.is_null() || sqlResult_.empty()) return;
        if (!sqlResult_.value("ok", false)) {
            ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", text(sqlResult_, "error").c_str());
            return;
        }
        const json& columns = sqlResult_.value("columns", json::array());
        const json& rows = sqlResult_.value("rows", json::array());
        ImGui::Text("%s", trf("{} row(s), {} changed, {} ms{}", rows.size(), sqlResult_.value("affected", 0), sqlResult_.value("ms", 0.0),
                              sqlResult_.value("truncated", false) ? tr(" (first 1000 shown)") : "").c_str());
        if (columns.empty()) return;
        const int count = std::min<int>(static_cast<int>(columns.size()), 63);
        if (ImGui::BeginTable("##sqlrows", count,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                  ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupScrollFreeze(0, 1);
            for (int c = 0; c < count; ++c) ImGui::TableSetupColumn(columns[c].get<std::string>().c_str());
            ImGui::TableHeadersRow();
            for (const json& row : rows) {
                ImGui::TableNextRow();
                for (int c = 0; c < count; ++c) {
                    ImGui::TableNextColumn();
                    if (row[c].is_null()) ImGui::TextDisabled("NULL");
                    else ImGui::TextUnformatted(cellText(row[c], columns[c].get<std::string>()).c_str());
                }
            }
            ImGui::EndTable();
        }
    }

    // state
    std::thread worker_;
    std::mutex mutex_;
    std::optional<std::pair<std::string, std::string>> done_;    // (tag, answer) from the worker
    std::vector<std::pair<std::string, std::string>> queued_;    // (tag, request) waiting for the worker
    bool busy_ = false;
    bool needRefresh_ = true;
    bool live_ = true;
    float liveTimer_ = 0;

    bool custom_ = false;
    std::string customProvider_ = "postgres";
    TextBuffer customConnection_;
    bool customReadOnly_ = true;

    std::string status_;
    bool statusOk_ = true;
    std::string message_;
    bool messageOk_ = true;
    std::map<std::string, std::string> testResult_;
    TextBuffer editorConnection_, buildConnection_;
    bool editorTyping_ = false, buildTyping_ = false;

    json tables_ = json::array();
    std::string table_;
    json rows_ = json::object();
    int offset_ = 0;
    TextBuffer where_, order_;
    int editing_ = -1;
    std::vector<TextBuffer> edits_;

    TextBuffer sql_;
    json sqlResult_ = json::object();
};

}  // namespace

std::unique_ptr<EditorPackage> createDatabaseEditor() { return std::make_unique<DatabaseEditor>(); }

}  // namespace me::editor

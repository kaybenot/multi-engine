// Window > Package Manager: the engine modules a project uses (switch them on / off) and the
// packages installed into it (Packages/<id>: C# scripts from git, a folder or a registry).
//
// A project package is a folder with a package.json:
//   { "id": "com.example.inventory", "name": "Inventory", "version": "1.0.0",
//     "description": "...", "author": "...", "url": "...", "dependencies": ["me.physics"] }
// and its C# code in Scripts/Shared, Scripts/Server, Scripts/Client (compiled with the game).
//
// A registry is a JSON file on a web server listing packages:
//   { "packages": [ { "id": "...", "name": "...", "version": "...", "description": "...",
//                     "git": "https://github.com/...git", "tag": "v1.0" } ] }
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>

#include "EditorApp.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

struct ProjectPackage {
    std::string id, name, version, description, author, url, source;
    std::vector<std::string> dependencies;
    fs::path folder;
    bool installed = false;  // folder exists
};

std::vector<ProjectPackage> scanPackages(const Project& project) {
    std::vector<ProjectPackage> list;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(project.packagesDir(), ec)) {
        if (!entry.is_directory()) continue;
        json j;
        ProjectPackage p;
        p.folder = entry.path();
        p.installed = true;
        p.id = pathToUtf8(entry.path().filename());
        if (scene::readJson(entry.path() / "package.json", j) && j.is_object()) {
            p.id = j.value("id", p.id);
            p.name = j.value("name", p.id);
            p.version = j.value("version", "");
            p.description = j.value("description", "");
            p.author = j.value("author", "");
            p.url = j.value("url", "");
            if (auto it = j.find("dependencies"); it != j.end() && it->is_array())
                for (const auto& d : *it)
                    if (d.is_string()) p.dependencies.push_back(d.get<std::string>());
        } else {
            p.name = p.id;
            p.description = "(no package.json)";
        }
        list.push_back(std::move(p));
    }
    // listed in the project settings but not on disk (fresh clone of the project, deleted folder)
    for (const PackageRef& ref : project.settings.packages.packages) {
        auto it = std::find_if(list.begin(), list.end(), [&](const ProjectPackage& p) { return p.id == ref.id; });
        if (it != list.end()) {
            it->source = ref.source;
            continue;
        }
        ProjectPackage p;
        p.id = p.name = ref.id;
        p.source = ref.source;
        list.push_back(std::move(p));
    }
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return list;
}

// Engine modules on disk that this editor does not contain yet (added, not compiled).
std::vector<ModuleInfo> modulesNeedingRebuild(const fs::path& engineDir) {
    std::vector<ModuleInfo> list;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(engineDir / "modules", ec)) {
        json j;
        ModuleInfo info;
        if (!scene::readJson(entry.path() / "module.json", j) || !ModuleInfo::fromJson(j, info)) continue;
        if (!ModuleCatalog::instance().find(info.id)) {
            info.folder = pathToUtf8(entry.path().lexically_relative(engineDir).generic_u8string());
            list.push_back(info);
        }
    }
    return list;
}

// "https://host/user/name.git#v1" -> url, ref, folder name
void splitGitUrl(const std::string& text, std::string& url, std::string& ref, std::string& name) {
    url = text;
    ref.clear();
    if (auto hash = url.find('#'); hash != std::string::npos) {
        ref = url.substr(hash + 1);
        url.resize(hash);
    }
    std::string s = url;
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    if (s.size() > 4 && s.substr(s.size() - 4) == ".git") s.resize(s.size() - 4);
    size_t slash = s.find_last_of("/\\:");
    name = slash == std::string::npos ? s : s.substr(slash + 1);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

ImVec4 kGreen(0.45f, 0.9f, 0.45f, 1), kGrey(0.6f, 0.6f, 0.6f, 1), kYellow(1, 0.8f, 0.35f, 1), kRed(1, 0.5f, 0.4f, 1);

}  // namespace

// ============================================================================ actions

void EditorApp::addPackageFromGit(const std::string& text, bool engineModule) {
    std::string url, ref, name;
    splitGitUrl(text, url, ref, name);
    if (url.empty() || name.empty()) return;
    const fs::path parent = engineModule ? options_.engineDir / "modules" : project_.packagesDir();
    std::error_code ec;
    fs::create_directories(parent, ec);
    if (fs::exists(parent / name, ec)) {
        logError("{}", trf("{} already exists in {}", name, pathToUtf8(parent)));
        return;
    }
    std::vector<std::string> args = {"clone", "--depth", "1"};
    if (!ref.empty()) args.insert(args.end(), {"--branch", ref});
    args.insert(args.end(), {url, name});
    const fs::path folder = parent / name;
    git_.runIn(parent, args, "clone", [this, folder, engineModule, text](bool ok, const std::string&) {
        if (!ok) return;
        if (engineModule) {
            logInfo("{}", trf("Engine module added to {}. Rebuild the editor (Tools > Rebuild Editor from Source) to compile it.", pathToUtf8(folder)));
            return;
        }
        json j;
        std::string id = pathToUtf8(folder.filename());
        if (scene::readJson(folder / "package.json", j) && j.is_object()) id = j.value("id", id);
        else logWarn("{}", trf("{} has no package.json - it is used as a plain folder of scripts.", pathToUtf8(folder.filename())));
        auto& refs = project_.settings.packages.packages;
        refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
        refs.push_back({id, "git+" + text});
        saveProjectSettings();
        logInfo("{}", trf("Package installed: {}", id));
        selectedPackage_ = "pkg:" + id;
        startScriptBuild();  // its C# scripts
    });
}

void EditorApp::addPackageFromFolder(const fs::path& source) {
    std::error_code ec;
    json j;
    std::string id = pathToUtf8(source.filename());
    if (scene::readJson(source / "package.json", j) && j.is_object()) id = j.value("id", id);
    const fs::path target = project_.packagesDir() / pathFromUtf8(id);
    if (fs::exists(target, ec)) {
        logError("{}", trf("{} already exists in {}", id, pathToUtf8(project_.packagesDir())));
        return;
    }
    fs::create_directories(project_.packagesDir(), ec);
    fs::copy(source, target, fs::copy_options::recursive, ec);
    if (ec) {
        logError("{}", trf("Cannot copy the package: {}", ec.message()));
        return;
    }
    auto& refs = project_.settings.packages.packages;
    refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
    refs.push_back({id, "file:" + pathToUtf8(source)});
    saveProjectSettings();
    logInfo("{}", trf("Package installed: {}", id));
    selectedPackage_ = "pkg:" + id;
    startScriptBuild();
}

void EditorApp::removePackage(const std::string& id) {
    for (const ProjectPackage& p : scanPackages(project_)) {
        if (p.id != id) continue;
        std::string error;
        if (p.installed && !moveToTrash(p.folder, &error)) {
            logError("{}", trf("Cannot delete {}: {}", pathToUtf8(p.folder), error));
            return;
        }
    }
    auto& refs = project_.settings.packages.packages;
    refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
    saveProjectSettings();
    logInfo("{}", trf("Package removed: {}", id));
    selectedPackage_.clear();
    startScriptBuild();
}

void EditorApp::updatePackage(const std::string& id) {
    for (const ProjectPackage& p : scanPackages(project_)) {
        if (p.id != id) continue;
        if (!p.installed) {  // restore from where it came from
            if (p.source.rfind("git+", 0) == 0) addPackageFromGit(p.source.substr(4), false);
            else if (p.source.rfind("file:", 0) == 0) addPackageFromFolder(pathFromUtf8(p.source.substr(5)));
            return;
        }
        git_.runIn(p.folder, {"pull", "--ff-only"}, "pull", [this](bool ok, const std::string&) {
            if (ok) startScriptBuild();
        });
    }
}

void EditorApp::fetchRegistry() {
    const std::string url = project_.settings.packages.registry;
    if (url.empty() || registryState_ == 1) return;
    if (registryThread_.joinable()) registryThread_.join();
    registryState_ = 1;
    registryStatus_ = tr("Loading...");
    registryThread_ = std::thread([this, url] {
        std::string out;
        int rc = GitClient::exec("curl -fsSL --max-time 20 " + GitClient::quote(url), out);
        json j = rc == 0 ? json::parse(out, nullptr, false) : json();
        std::lock_guard lock(registryMutex_);
        if (rc != 0) {
            registryIndex_ = json();
            registryStatus_ = "curl: " + out.substr(0, 200);
        } else if (j.is_discarded() || !j.is_object() || !j.contains("packages")) {
            registryIndex_ = json();
            registryStatus_ = "not a package index (expected {\"packages\": [...]})";
        } else {
            registryIndex_ = j["packages"];
            registryStatus_.clear();
        }
        registryState_ = 2;
    });
}

// ============================================================================ window

void EditorApp::drawPackageManager() {
    ImGui::SetNextWindowSize(ImVec2(900, 560), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Package Manager", "PackageManager").c_str(), &windowOpen("PackageManager"))) {
        ImGui::End();
        return;
    }
    // toolbar
    if (ImGui::Button(tr("+ Add"))) ImGui::OpenPopup("add");
    if (ImGui::BeginPopup("add")) {
        if (ImGui::MenuItem(tr("Package from git URL..."))) {
            packageAsEngineModule_ = false;
            openModal(Modal::AddPackage);
        }
        if (ImGui::MenuItem(tr("Package from folder..."))) showOpenDialog(DialogKind::PackageFolder);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Engine module (C++) from git URL..."))) {
            packageAsEngineModule_ = true;
            openModal(Modal::AddPackage);
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    static char filter[64] = {};
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##filter", tr("search"), filter, sizeof(filter));
    if (git_.busy()) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "git %s...", git_.currentLabel().c_str());
    } else if (session_) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "%s", tr("Changes stop play mode."));
    }

    const std::string f = lower(filter);
    auto matches = [&](const std::string& a, const std::string& b) { return f.empty() || lower(a).find(f) != std::string::npos || lower(b).find(f) != std::string::npos; };
    const std::vector<ProjectPackage> packages = scanPackages(project_);
    const std::vector<ModuleInfo> pending = modulesNeedingRebuild(options_.engineDir);

    // ---- list
    if (ImGui::BeginChild("list", ImVec2(330, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) {
        ImGui::SeparatorText(tr("Engine modules"));
        std::string category;
        std::vector<const ModuleCatalog::Entry*> entries;
        for (const auto& e : ModuleCatalog::instance().entries()) entries.push_back(&e);
        std::sort(entries.begin(), entries.end(), [](auto* a, auto* b) {
            return a->info.category != b->info.category ? a->info.category < b->info.category : a->info.name < b->info.name;
        });
        for (const auto* e : entries) {
            if (!matches(e->info.name, e->info.id)) continue;
            if (e->info.category != category) {
                category = e->info.category;
                ImGui::TextDisabled("%s", tr(category.c_str()));
            }
            const bool on = modules_.enabled(e->info.id);
            ImGui::PushID(e->info.id.c_str());
            bool check = on;
            ImGui::BeginDisabled(e->info.required);
            if (ImGui::Checkbox("##on", &check)) setModuleEnabled(e->info.id, check);
            ImGui::EndDisabled();
            if (e->info.required && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Required: the engine needs it."));
            ImGui::SameLine();
            if (ImGui::Selectable(e->info.name.c_str(), selectedPackage_ == "mod:" + e->info.id)) selectedPackage_ = "mod:" + e->info.id;
            ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 50);
            ImGui::TextDisabled("%s", e->info.version.c_str());
            ImGui::PopID();
        }
        for (const ModuleInfo& m : pending) {
            if (!matches(m.name, m.id)) continue;
            ImGui::PushID(m.id.c_str());
            ImGui::TextColored(kYellow, "!");
            ImGui::SameLine();
            if (ImGui::Selectable(m.name.c_str(), selectedPackage_ == "new:" + m.id)) selectedPackage_ = "new:" + m.id;
            ImGui::PopID();
        }

        ImGui::SeparatorText(tr("Project packages"));
        if (packages.empty()) ImGui::TextDisabled("%s", tr("None. + Add installs one from git or a folder."));
        for (const ProjectPackage& p : packages) {
            if (!matches(p.name, p.id)) continue;
            ImGui::PushID(p.id.c_str());
            ImGui::TextColored(p.installed ? kGreen : kRed, "%s", p.installed ? "*" : "!");
            ImGui::SameLine();
            if (ImGui::Selectable(p.name.c_str(), selectedPackage_ == "pkg:" + p.id)) selectedPackage_ = "pkg:" + p.id;
            ImGui::PopID();
        }

        ImGui::SeparatorText(tr("Registry"));
        std::string registry = project_.settings.packages.registry;
        char buf[512] = {};
        std::strncpy(buf, registry.c_str(), sizeof(buf) - 1);
        ImGui::SetNextItemWidth(-60);
        if (ImGui::InputTextWithHint("##registry", "https://example.com/packages.json", buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
            project_.settings.packages.registry = buf;
            saveProjectSettings();
            fetchRegistry();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(project_.settings.packages.registry.empty() || registryState_ == 1);
        if (ImGui::Button(tr("Load"))) fetchRegistry();
        ImGui::EndDisabled();
        if (project_.settings.packages.registry.empty())
            ImGui::TextWrapped("%s", tr("A registry is a JSON list of packages on a web page (e.g. a file in a GitHub repository). Paste its URL to browse and install them here."));
        std::lock_guard lock(registryMutex_);
        if (!registryStatus_.empty()) ImGui::TextColored(registryState_ == 1 ? kYellow : kRed, "%s", registryStatus_.c_str());
        if (registryIndex_.is_array()) {
            for (const auto& r : registryIndex_) {
                if (!r.is_object()) continue;
                const std::string id = r.value("id", ""), name = r.value("name", id);
                if (id.empty() || !matches(name, id)) continue;
                const bool installed = std::any_of(packages.begin(), packages.end(), [&](const auto& p) { return p.id == id && p.installed; });
                ImGui::PushID(id.c_str());
                ImGui::TextColored(installed ? kGreen : kGrey, "%s", installed ? "*" : "+");
                ImGui::SameLine();
                if (ImGui::Selectable(name.c_str(), selectedPackage_ == "reg:" + id)) selectedPackage_ = "reg:" + id;
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();

    // ---- details
    ImGui::BeginChild("details", ImVec2(0, 0), ImGuiChildFlags_Borders);
    auto field = [](const char* label, const std::string& value) {
        if (value.empty()) return;
        ImGui::TextDisabled("%s", label);
        ImGui::SameLine(110);
        ImGui::TextWrapped("%s", value.c_str());
    };
    const std::string kind = selectedPackage_.size() > 4 ? selectedPackage_.substr(0, 4) : std::string();
    const std::string id = selectedPackage_.size() > 4 ? selectedPackage_.substr(4) : std::string();
    if (kind == "mod:") {
        if (const ModuleCatalog::Entry* e = ModuleCatalog::instance().find(id)) {
            const ModuleInfo& m = e->info;
            const bool on = modules_.enabled(m.id);
            ImGui::Text("%s", m.name.c_str());
            ImGui::TextColored(m.required ? kGrey : on ? kGreen : kGrey, "%s", m.required ? tr("Built-in, required") : on ? tr("Enabled") : tr("Disabled"));
            ImGui::Separator();
            ImGui::TextWrapped("%s", tr(m.description.c_str()));
            ImGui::Spacing();
            field(tr("Id"), m.id);
            field(tr("Version"), m.version);
            field(tr("Author"), m.author);
            field(tr("Link"), m.url);
            field(tr("Folder"), m.folder);
            std::string where;
            if (m.contexts & kModuleServer) where += std::string(tr("game server")) + ", ";
            if (m.contexts & kModuleClient) where += std::string(tr("game client")) + ", ";
            if (m.contexts & kModuleEditor) where += std::string(tr("editor")) + ", ";
            if (where.size() > 2) where.resize(where.size() - 2);
            field(tr("Runs in"), where);
            std::string deps;
            for (const auto& d : m.dependencies) deps += (deps.empty() ? "" : ", ") + d;
            field(tr("Needs"), deps);
            // who needs this one
            std::string usedBy;
            for (const auto& other : ModuleCatalog::instance().entries())
                if (modules_.enabled(other.info.id) && std::find(other.info.dependencies.begin(), other.info.dependencies.end(), m.id) != other.info.dependencies.end())
                    usedBy += (usedBy.empty() ? "" : ", ") + other.info.name;
            field(tr("Needed by"), usedBy);
            ImGui::Spacing();
            if (!m.required) {
                if (on && ImGui::Button(tr("Disable"), ImVec2(140, 0))) setModuleEnabled(m.id, false);
                if (!on && ImGui::Button(tr("Enable"), ImVec2(140, 0))) setModuleEnabled(m.id, true);
                ImGui::TextDisabled("%s", tr("Disabled modules cost nothing: no components, no code running. Scene data of their components is kept."));
            }
        }
    } else if (kind == "new:") {
        for (const ModuleInfo& m : pending) {
            if (m.id != id) continue;
            ImGui::Text("%s", m.name.c_str());
            ImGui::TextColored(kYellow, "%s", tr("Added to the engine, not compiled yet"));
            ImGui::Separator();
            ImGui::TextWrapped("%s", m.description.c_str());
            field(tr("Folder"), m.folder);
            if (ImGui::Button(tr("Rebuild Editor from Source"))) runOrAskToSave([this] { rebuildEditorFromSource(); });
        }
    } else if (kind == "pkg:") {
        for (const ProjectPackage& p : packages) {
            if (p.id != id) continue;
            ImGui::Text("%s", p.name.c_str());
            ImGui::TextColored(p.installed ? kGreen : kRed, "%s", p.installed ? tr("Installed") : tr("Missing: listed in the project settings, folder not found"));
            ImGui::Separator();
            ImGui::TextWrapped("%s", p.description.c_str());
            field(tr("Id"), p.id);
            field(tr("Version"), p.version);
            field(tr("Author"), p.author);
            field(tr("Link"), p.url);
            field(tr("Source"), p.source);
            if (p.installed) field(tr("Folder"), pathToUtf8(p.folder.lexically_relative(project_.root)));
            std::string deps;
            for (const auto& d : p.dependencies) deps += (deps.empty() ? "" : ", ") + d;
            field(tr("Needs"), deps);
            for (const auto& d : p.dependencies)
                if (ModuleCatalog::instance().find(d) && !modules_.enabled(d)) ImGui::TextColored(kRed, "%s", trf("Needs the module {} (disabled)", d).c_str());
            ImGui::Spacing();
            ImGui::BeginDisabled(git_.busy());
            if (!p.installed && ImGui::Button(tr("Restore"), ImVec2(140, 0))) updatePackage(p.id);
            if (p.installed && p.source.rfind("git+", 0) == 0 && ImGui::Button(tr("Update (git pull)"), ImVec2(140, 0))) updatePackage(p.id);
            ImGui::SameLine();
            if (ImGui::Button(tr("Remove"), ImVec2(140, 0))) removePackage(p.id);
            if (p.installed) {
                ImGui::SameLine();
                if (ImGui::Button(tr("Show in Explorer"))) revealInFileManager(p.folder);
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("%s", tr("C# in Scripts/Shared, Scripts/Server and Scripts/Client of a package is compiled with the game."));
        }
    } else if (kind == "reg:") {
        std::lock_guard lock(registryMutex_);
        if (registryIndex_.is_array())
            for (const auto& r : registryIndex_) {
                if (!r.is_object() || r.value("id", "") != id) continue;
                ImGui::Text("%s", r.value("name", id).c_str());
                ImGui::Separator();
                ImGui::TextWrapped("%s", r.value("description", "").c_str());
                field(tr("Id"), id);
                field(tr("Version"), r.value("version", ""));
                field(tr("Author"), r.value("author", ""));
                field(tr("Source"), r.value("git", ""));
                const bool installed = std::any_of(packages.begin(), packages.end(), [&](const auto& p) { return p.id == id && p.installed; });
                ImGui::BeginDisabled(installed || git_.busy() || r.value("git", "").empty());
                if (ImGui::Button(installed ? tr("Installed") : tr("Install"), ImVec2(140, 0))) {
                    std::string source = r.value("git", "");
                    if (!r.value("tag", "").empty()) source += "#" + r.value("tag", "");
                    addPackageFromGit(source, r.value("engineModule", false));
                }
                ImGui::EndDisabled();
            }
    } else {
        ImGui::TextWrapped("%s", tr("Engine modules are parts of the engine a project can switch off (physics, profiler, version control, ...). Packages add C# code to a project; they come from git, a folder or a registry."));
    }
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace me::editor

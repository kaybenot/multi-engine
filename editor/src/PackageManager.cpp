// Window > Package Manager: the packages a project uses. Engine packages ship with the engine
// (switch them on / off); project packages are installed into Packages/<id> from git, a folder
// or a registry. Both are the same thing (see core/include/me/packages/Package.h):
//   Packages/com.example.inventory/
//     package.json      { "id": "com.example.inventory", "displayName": "Inventory", "version": "1.0.0",
//                         "dependencies": { "me.physics": "^0.4.0" }, "native": ["runtime"], ... }
//     Scripts/Shared|Server|Client/   C# compiled with the game
//     Native/CMakeLists.txt           C++ built by the editor against the engine's SDK (optional)
//     Documentation~/  Samples~/      manual and examples (Import in the details)
//
// A registry is a JSON file on a web server listing packages:
//   { "packages": [ { "id": "...", "name": "...", "version": "...", "description": "...",
//                     "git": "https://github.com/...git", "tag": "v1.0" } ] }
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>

#include "EditorApp.h"
#include "me/editor/EditorUi.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// A project package: installed (Packages/<id>/package.json, in the catalog) or only listed in
// Packages.json (a fresh clone of the project: Restore brings it back).
struct ProjectPackage {
    std::string id;
    std::string source;          // where it came from (Packages.json)
    const PackageManifest* manifest = nullptr;  // nullptr: not on disk
};

std::vector<ProjectPackage> projectPackages(const Project& project) {
    std::vector<ProjectPackage> list;
    for (const PackageManifest& m : PackageCatalog::instance().packages())
        if (m.source == PackageSource::Project) list.push_back({m.id, "", &m});
    for (const PackageRef& ref : project.settings.packages.installed) {
        auto it = std::find_if(list.begin(), list.end(), [&](const ProjectPackage& p) { return p.id == ref.id; });
        if (it != list.end()) it->source = ref.source;
        else list.push_back({ref.id, ref.source, nullptr});
    }
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
        const std::string& an = a.manifest ? a.manifest->displayName : a.id;
        const std::string& bn = b.manifest ? b.manifest->displayName : b.id;
        return an < bn;
    });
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

void EditorApp::addPackageFromGit(const std::string& text) {
    std::string url, ref, name;
    splitGitUrl(text, url, ref, name);
    if (url.empty() || name.empty()) return;
    const fs::path parent = project_.packagesDir();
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
    git_.runIn(parent, args, "clone", [this, folder, text](bool ok, const std::string&) {
        if (!ok) return;
        json j;
        std::string id = pathToUtf8(folder.filename());
        if (scene::readJson(folder / "package.json", j) && j.is_object()) id = j.value("id", id);
        else logWarn("{}", trf("{} has no package.json - it is used as a plain folder of scripts.", pathToUtf8(folder.filename())));
        auto& refs = project_.settings.packages.installed;
        refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
        refs.push_back({id, "git+" + text});
        saveProjectSettings();
        logInfo("{}", trf("Package installed: {}", id));
        selectedPackage_ = "pkg:" + id;
        onPackagesInstalled();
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
    auto& refs = project_.settings.packages.installed;
    refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
    refs.push_back({id, "file:" + pathToUtf8(source)});
    saveProjectSettings();
    logInfo("{}", trf("Package installed: {}", id));
    selectedPackage_ = "pkg:" + id;
    onPackagesInstalled();
}

void EditorApp::removePackage(const std::string& id) {
    for (const ProjectPackage& p : projectPackages(project_)) {
        if (p.id != id || !p.manifest) continue;
        std::string error;
        const fs::path folder = p.manifest->folder;
        if (!moveToTrash(folder, &error)) {
            logError("{}", trf("Cannot delete {}: {}", pathToUtf8(folder), error));
            return;
        }
    }
    auto& refs = project_.settings.packages.installed;
    refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
    saveProjectSettings();
    logInfo("{}", trf("Package removed: {}", id));
    selectedPackage_.clear();
    onPackagesInstalled();
}

void EditorApp::updatePackage(const std::string& id) {
    for (const ProjectPackage& p : projectPackages(project_)) {
        if (p.id != id) continue;
        if (!p.manifest) {  // restore from where it came from
            if (p.source.rfind("git+", 0) == 0) addPackageFromGit(p.source.substr(4));
            else if (p.source.rfind("file:", 0) == 0) addPackageFromFolder(pathFromUtf8(p.source.substr(5)));
            return;
        }
        git_.runIn(p.manifest->folder, {"pull", "--ff-only"}, "pull", [this](bool ok, const std::string&) {
            if (ok) onPackagesInstalled();
        });
        return;
    }
}

// After installing, removing or updating project packages: find them again, build their native
// code (in the background; they are loaded when it is done) and their C# with the scripts.
void EditorApp::onPackagesInstalled() {
    reloadPackages();
    buildOutdatedPackages();
    startScriptBuild();
}

void EditorApp::importSample(const PackageManifest& m, const PackageSample& sample) {
    std::error_code ec;
    const fs::path from = m.folder / pathFromUtf8(sample.path);
    const fs::path to = project_.assetsDir() / "Samples" / pathFromUtf8(m.displayName) / pathFromUtf8(sample.name);
    if (!fs::is_directory(from, ec)) {
        logError("{}", trf("Sample not found: {}", pathToUtf8(from)));
        return;
    }
    if (fs::exists(to, ec)) {
        logWarn("{}", trf("{} is already imported: delete it first to import it again.", pathToUtf8(to.lexically_relative(project_.root))));
        return;
    }
    fs::create_directories(to.parent_path(), ec);
    fs::copy(from, to, fs::copy_options::recursive, ec);
    if (ec) {
        logError("{}", trf("Cannot copy the sample: {}", ec.message()));
        return;
    }
    // a sample may bring packages of its own (a native package with an audio effect): they belong in the project's
    // Packages/ folder, where packages are found
    if (fs::is_directory(to / "Packages", ec)) {
        for (const auto& entry : fs::directory_iterator(to / "Packages", ec)) {
            const fs::path target = project_.root / "Packages" / entry.path().filename();
            if (fs::exists(target, ec)) {
                logWarn("{}", trf("The package {} of the sample is in the project already: it stays as it is.", pathToUtf8(entry.path().filename())));
                continue;
            }
            fs::create_directories(target.parent_path(), ec);
            fs::rename(entry.path(), target, ec);
            if (!ec) logInfo("{}", trf("The sample's package {} is in Packages/ (build it in the Package Manager).", pathToUtf8(entry.path().filename())));
        }
        fs::remove_all(to / "Packages", ec);
        PackageCatalog::instance().scanProject(project_.root);
    }
    // ... and sounds and audio events go into the project's Audio/ folder (the sound project), next to its own (a file
    // that is there already stays: its .meta keeps the ids the sample's events name)
    if (fs::is_directory(to / "Audio", ec)) {
        const fs::path audio = project_.audioDir();
        int moved = 0;
        for (auto it = fs::recursive_directory_iterator(to / "Audio", ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file()) continue;
            const fs::path target = audio / it->path().lexically_relative(to / "Audio");
            if (fs::exists(target)) continue;
            std::error_code mec;
            fs::create_directories(target.parent_path(), mec);
            fs::copy_file(it->path(), target, mec);
            if (!mec) ++moved;
        }
        ec.clear();
        fs::remove_all(to / "Audio", ec);
        logInfo("{}", trf("The sample's sounds and audio events are in Audio/ ({} files).", moved));
    }
    logInfo("{}", trf("Sample imported: {}", pathToUtf8(to.lexically_relative(project_.root))));
    refreshAssets();
    startScriptBuild();  // samples may bring scripts
    contentFolder_ = to;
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
    ImGui::SetNextWindowSize(ImVec2(940, 600), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Package Manager", "PackageManager").c_str(), &windowOpen("PackageManager"))) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // installing / removing packages: actions with a confirmation
    // toolbar
    if (ui::button(tr("+ Add"))) ImGui::OpenPopup("add");
    if (ImGui::BeginPopup("add")) {
        if (ImGui::MenuItem(tr("Package from git URL..."))) openModal(Modal::AddPackage);
        if (ImGui::MenuItem(tr("Package from folder..."))) showOpenDialog(DialogKind::PackageFolder);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    static char filter[64] = {};
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##filter", tr("search"), filter, sizeof(filter));
    if (git_.busy()) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "git %s...", git_.currentLabel().c_str());
    } else if (build_.packages.job.running()) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "%s", tr("Building C++ of packages..."));
    } else if (play_.running()) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "%s", tr("Changes stop play mode."));
    }

    const std::string f = lower(filter);
    auto matches = [&](const std::string& a, const std::string& b) { return f.empty() || lower(a).find(f) != std::string::npos || lower(b).find(f) != std::string::npos; };
    const std::vector<ProjectPackage> packages = projectPackages(project_);
    const PackageCatalog& catalog = PackageCatalog::instance();

    auto row = [&](const PackageManifest& m) {
        const bool on = packages_.enabled(m.id);
        ImGui::PushID(m.id.c_str());
        bool check = on;
        ImGui::BeginDisabled(m.required);
        if (ImGui::Checkbox("##on", &check)) setPackageEnabled(m.id, check);
        ImGui::EndDisabled();
        if (m.required && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Required: the engine needs it."));
        ImGui::SameLine();
        const std::string key = "pkg:" + m.id;
        if (ImGui::Selectable(m.displayName.c_str(), selectedPackage_ == key)) selectedPackage_ = key;
        ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 50);
        ImGui::TextDisabled("%s", m.version.c_str());
        ImGui::PopID();
    };

    // ---- list
    if (ImGui::BeginChild("list", ImVec2(340, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) {
        ImGui::SeparatorText(tr("Engine packages"));
        std::vector<const PackageManifest*> engine;
        for (const PackageManifest& m : catalog.packages())
            if (m.source != PackageSource::Project) engine.push_back(&m);
        std::sort(engine.begin(), engine.end(), [](auto* a, auto* b) {
            return a->category != b->category ? a->category < b->category : a->displayName < b->displayName;
        });
        std::string category;
        for (const PackageManifest* m : engine) {
            if (!matches(m->displayName, m->id)) continue;
            if (m->category != category) {
                category = m->category;
                ImGui::TextDisabled("%s", tr(category.c_str()));
            }
            row(*m);
        }

        ImGui::SeparatorText(tr("Project packages"));
        if (packages.empty()) ui::hint(tr("None. + Add installs one from git or a folder."));
        for (const ProjectPackage& p : packages) {
            if (p.manifest) {
                if (matches(p.manifest->displayName, p.id)) row(*p.manifest);
                continue;
            }
            if (!matches(p.id, p.id)) continue;
            ImGui::PushID(p.id.c_str());
            ImGui::TextColored(kRed, "!");
            ImGui::SameLine();
            if (ImGui::Selectable(p.id.c_str(), selectedPackage_ == "missing:" + p.id)) selectedPackage_ = "missing:" + p.id;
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
        if (ui::button(tr("Load"))) fetchRegistry();
        ImGui::EndDisabled();
        if (project_.settings.packages.registry.empty())
            ImGui::TextWrapped("%s", tr("A registry is a JSON list of packages on a web page (e.g. a file in a GitHub repository). Paste its URL to browse and install them here."));
        std::lock_guard lock(registryMutex_);
        if (!registryStatus_.empty()) ImGui::TextColored(registryState_ == 1 ? kYellow : kRed, "%s", registryStatus_.c_str());
        if (registryIndex_.is_array()) {
            for (const auto& r : registryIndex_) {
                if (!r.is_object()) continue;
                const std::string id = r.value("id", ""), name = r.value("displayName", r.value("name", id));
                if (id.empty() || !matches(name, id)) continue;
                const bool installed = catalog.find(id) != nullptr;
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
        ImGui::SameLine(120);
        ImGui::TextWrapped("%s", value.c_str());
    };
    const size_t colon = selectedPackage_.find(':');
    const std::string kind = colon == std::string::npos ? std::string() : selectedPackage_.substr(0, colon + 1);
    const std::string id = colon == std::string::npos ? std::string() : selectedPackage_.substr(colon + 1);
    if (kind == "pkg:") {
        if (const PackageManifest* found = catalog.find(id)) {
            const PackageManifest& m = *found;
            const bool on = packages_.enabled(m.id);
            const bool project = m.source == PackageSource::Project;
            ImGui::Text("%s", m.displayName.c_str());
            ImGui::TextColored(on ? kGreen : kGrey, "%s", m.required ? tr("Required") : on ? tr("Enabled") : tr("Disabled"));
            ImGui::SameLine();
            ImGui::TextDisabled("%s", project ? tr("project package") : tr("engine package"));
            ImGui::Separator();
            ImGui::TextWrapped("%s", tr(m.description.c_str()));
            ImGui::Spacing();
            if (ui::button(tr("Documentation"))) openDocumentation("packages/" + m.id + "/index.html");
            ImGui::SameLine();
            if (ui::button(tr("Show in Explorer"))) revealInFileManager(m.folder);
            ImGui::Spacing();
            field(tr("Id"), m.id);
            field(tr("Version"), m.version);
            field(tr("Engine"), m.engine.empty() ? std::string() : ">= " + m.engine);
            field(tr("Author"), m.author);
            field(tr("License"), m.license);
            field(tr("Link"), m.url);
            if (project)
                for (const ProjectPackage& p : packages)
                    if (p.id == m.id) field(tr("Source"), p.source);
            std::string where;
            if (m.contexts & kContextServer) where += std::string(tr("game server")) + ", ";
            if (m.contexts & kContextClient) where += std::string(tr("game client")) + ", ";
            if (m.contexts & kContextEditor) where += std::string(tr("editor")) + ", ";
            if (where.size() > 2) where.resize(where.size() - 2);
            field(tr("Runs in"), where);
            std::string deps;
            for (const PackageDependency& d : m.dependencies)
                deps += (deps.empty() ? "" : ", ") + d.id + (d.version.empty() ? "" : " " + d.version) + (d.optional ? std::string(" (") + tr("optional") + ")" : "");
            field(tr("Needs"), deps);
            for (const PackageDependency& d : m.dependencies) {
                if (d.optional) continue;
                const PackageManifest* dm = catalog.find(d.id);
                if (!dm) ImGui::TextColored(kRed, "%s", trf("Needs {}, which is not installed", d.id).c_str());
                else if (!versionMatches(dm->version, d.version)) ImGui::TextColored(kRed, "%s", trf("Needs {} {}, installed is {}", d.id, d.version, dm->version).c_str());
            }
            std::string usedBy;
            for (const PackageManifest& other : catalog.packages()) {
                if (!packages_.enabled(other.id)) continue;
                for (const PackageDependency& d : other.dependencies)
                    if (d.id == m.id && !d.optional) usedBy += (usedBy.empty() ? "" : ", ") + other.displayName;
            }
            field(tr("Needed by"), usedBy);
            std::string code;
            if (m.nativeRuntime) code += "C++ (runtime)";
            if (m.nativeEditor) code += std::string(code.empty() ? "" : ", ") + "C++ (editor)";
            for (const std::string& a : m.managed) code += (code.empty() ? "" : ", ") + a + ".dll";
            field(tr("Code"), code);

            // native code of a project package: built by the editor
            if (hasNativeSource(m)) {
                ImGui::Spacing();
                const bool outdated = nativePackageOutdated(m);
                ImGui::TextColored(outdated ? kYellow : kGreen, "%s", outdated ? tr("C++ code changed: not built yet") : tr("C++ code built"));
                ImGui::SameLine();
                ImGui::BeginDisabled(build_.packages.job.running());
                if (ui::smallButton(tr("Build"))) startPackageBuild({m.id});
                ImGui::EndDisabled();
                ui::hint(tr("Native/ is compiled against the engine's SDK into Library/PackageBuilds (no engine source needed)."));
            }

            // samples
            if (!m.samples.empty()) {
                ImGui::SeparatorText(tr("Samples"));
                for (const PackageSample& sample : m.samples) {
                    ImGui::PushID(sample.path.c_str());
                    ImGui::BeginDisabled(!projectOpen_);
                    if (ui::button(tr("Import"))) importSample(m, sample);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::TextUnformatted(tr(sample.name.c_str()));
                    if (!sample.description.empty()) {
                        ImGui::Indent(60);
                        ImGui::TextWrapped("%s", tr(sample.description.c_str()));
                        ImGui::Unindent(60);
                    }
                    ImGui::PopID();
                }
                ui::hint(tr("Imported into Assets/Samples/<package>/<sample>: a copy you can change freely."));
            }

            ImGui::Spacing();
            ImGui::Separator();
            if (!m.required) {
                if (on && ui::button(tr("Disable"), ui::Icon::None, nullptr, false, 140)) setPackageEnabled(m.id, false);
                if (!on && ui::button(tr("Enable"), ui::Icon::None, nullptr, false, 140)) setPackageEnabled(m.id, true);
                ImGui::SameLine();
            }
            if (project) {
                ImGui::BeginDisabled(git_.busy());
                bool fromGit = false;
                for (const ProjectPackage& p : packages)
                    if (p.id == m.id && p.source.rfind("git+", 0) == 0) fromGit = true;
                if (fromGit && ui::button(tr("Update (git pull)"), ui::Icon::None, nullptr, false, 140)) updatePackage(m.id);
                if (fromGit) ImGui::SameLine();
                if (ui::button(tr("Remove"), ui::Icon::None, nullptr, false, 140)) removePackage(m.id);
                ImGui::EndDisabled();
            }
            if (!m.required) ui::hint(tr("Disabled packages cost nothing: no components, no code running. Scene data of their components is kept."));
        }
    } else if (kind == "missing:") {
        for (const ProjectPackage& p : packages) {
            if (p.id != id || p.manifest) continue;
            ImGui::Text("%s", p.id.c_str());
            ImGui::TextColored(kRed, "%s", tr("Missing: listed in the project settings, folder not found"));
            ImGui::Separator();
            field(tr("Source"), p.source);
            ImGui::BeginDisabled(git_.busy());
            if (ui::button(tr("Restore"), ui::Icon::None, nullptr, false, 140)) updatePackage(p.id);
            ImGui::SameLine();
            if (ui::button(tr("Remove"), ui::Icon::None, nullptr, false, 140)) removePackage(p.id);
            ImGui::EndDisabled();
        }
    } else if (kind == "reg:") {
        std::lock_guard lock(registryMutex_);
        if (registryIndex_.is_array())
            for (const auto& r : registryIndex_) {
                if (!r.is_object() || r.value("id", "") != id) continue;
                ImGui::Text("%s", r.value("displayName", r.value("name", id)).c_str());
                ImGui::Separator();
                ImGui::TextWrapped("%s", r.value("description", "").c_str());
                field(tr("Id"), id);
                field(tr("Version"), r.value("version", ""));
                field(tr("Author"), r.value("author", ""));
                field(tr("License"), r.value("license", ""));
                field(tr("Source"), r.value("git", ""));
                const bool installed = catalog.find(id) != nullptr;
                ImGui::BeginDisabled(installed || git_.busy() || r.value("git", "").empty());
                if (ui::button(installed ? tr("Installed") : tr("Install"), ui::Icon::None, nullptr, false, 140)) {
                    std::string source = r.value("git", "");
                    if (!r.value("tag", "").empty()) source += "#" + r.value("tag", "");
                    addPackageFromGit(source);
                }
                ImGui::EndDisabled();
            }
    } else {
        ImGui::TextWrapped("%s", tr("Everything the engine does beyond its core is a package: networking, physics, rendering, scripting, editor tools. Engine packages ship with the engine; project packages are installed into Packages/ from git, a folder or a registry. A package may bring C# (compiled with the game), C++ (built by the editor against the engine's SDK), a manual and samples."));
    }
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace me::editor

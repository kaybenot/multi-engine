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
// A registry is a JSON file listing packages that live in their own repositories (me/packages/PackageRegistry.h):
// the engine's public one is a GitHub repository (kDefaultPackageRegistry). A version is a .tar.gz from the
// package repository's Releases: the editor downloads it, checks its SHA-256 and the publisher's signature
// (me/packages/PackageSigning.h) and only then moves it into Packages/<id>. The index also names signing keys that are
// not trusted any more ("revokedKeys"): updateRevokedKeys. See docs/design/package-registry.md.
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>

#include <imgui.h>

#include "BuildService.h"
#include "EditorOptions.h"
#include "EditorSettings.h"
#include "PackageManagerPanel.h"
#include "PlayService.h"
#include "ProjectTools.h"
#include "me/editor/EditorContext.h"
#include "me/editor/Git.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/packages/Package.h"
#include "me/editor/EditorUi.h"
#include "me/assets/Scene.h"
#include "me/core/EngineVersion.h"
#include "me/core/Log.h"
#include "me/core/Sha256.h"
#include "me/packages/PackageRegistry.h"
#include "me/packages/PackageSigning.h"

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

// a is a newer version than b
bool versionNewer(const std::string& a, const std::string& b) {
    Version va, vb;
    return Version::parse(a, va) && Version::parse(b, vb) && vb < va;
}

ImVec4 kGreen(0.45f, 0.9f, 0.45f, 1), kGrey(0.6f, 0.6f, 0.6f, 1), kYellow(1, 0.8f, 0.35f, 1), kRed(1, 0.5f, 0.4f, 1);

}  // namespace

void PackageManagerPanel::wait() {
    if (indexThread_.joinable()) indexThread_.join();
    if (install_.thread.joinable()) install_.thread.join();
    vendor_.wait();
}

// ============================================================================ actions

void PackageManagerPanel::addFromGit(const std::string& text) {
    const Project& project = context_.editor.project();
    std::string url, ref, name;
    splitGitUrl(text, url, ref, name);
    if (url.empty() || name.empty()) return;
    const fs::path parent = project.packagesDir();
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
        auto& refs = context_.editor.projectSettings().packages.installed;
        refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
        refs.push_back({id, "git+" + text});
        context_.editor.saveProjectSettings();
        logInfo("{}", trf("Package installed: {}", id));
        selected_ = "pkg:" + id;
        packagesChanged();
    });
}

void PackageManagerPanel::addFromFolder(const fs::path& source) {
    const Project& project = context_.editor.project();
    std::error_code ec;
    json j;
    std::string id = pathToUtf8(source.filename());
    if (scene::readJson(source / "package.json", j) && j.is_object()) id = j.value("id", id);
    const fs::path target = project.packagesDir() / pathFromUtf8(id);
    if (fs::exists(target, ec)) {
        logError("{}", trf("{} already exists in {}", id, pathToUtf8(project.packagesDir())));
        return;
    }
    fs::create_directories(project.packagesDir(), ec);
    fs::copy(source, target, fs::copy_options::recursive, ec);
    if (ec) {
        logError("{}", trf("Cannot copy the package: {}", ec.message()));
        return;
    }
    auto& refs = context_.editor.projectSettings().packages.installed;
    refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
    refs.push_back({id, "file:" + pathToUtf8(source)});
    context_.editor.saveProjectSettings();
    logInfo("{}", trf("Package installed: {}", id));
    selected_ = "pkg:" + id;
    packagesChanged();
}

void PackageManagerPanel::remove(const std::string& id) {
    for (const ProjectPackage& p : projectPackages(context_.editor.project())) {
        if (p.id != id || !p.manifest) continue;
        std::string error;
        const fs::path folder = p.manifest->folder;
        if (!moveToTrash(folder, &error)) {
            logError("{}", trf("Cannot delete {}: {}", pathToUtf8(folder), error));
            return;
        }
    }
    auto& refs = context_.editor.projectSettings().packages.installed;
    refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == id; }), refs.end());
    context_.editor.saveProjectSettings();
    logInfo("{}", trf("Package removed: {}", id));
    selected_.clear();
    packagesChanged();
}

void PackageManagerPanel::update(const std::string& id) {
    for (const ProjectPackage& p : projectPackages(context_.editor.project())) {
        if (p.id != id) continue;
        if (p.source.rfind("registry:", 0) == 0) {  // registry:<id>@<version>: the same version back, or the newest
            const size_t at = p.source.rfind('@');
            installFromRegistry(id, p.manifest || at == std::string::npos ? std::string() : p.source.substr(at + 1));
            return;
        }
        if (!p.manifest) {  // restore from where it came from
            if (p.source.rfind("git+", 0) == 0) addFromGit(p.source.substr(4));
            else if (p.source.rfind("file:", 0) == 0) addFromFolder(pathFromUtf8(p.source.substr(5)));
            return;
        }
        git_.runIn(p.manifest->folder, {"pull", "--ff-only"}, "pull", [this](bool ok, const std::string&) {
            if (ok) packagesChanged();
        });
        return;
    }
}

// After installing, removing or updating project packages: find them again, build their native
// code (in the background; they are loaded when it is done) and their C# with the scripts.
void PackageManagerPanel::packagesChanged() {
    host_.reload();
    host_.buildOutdated();
    context_.editor.buildScripts();
}

void PackageManagerPanel::importSample(const PackageManifest& m, const PackageSample& sample) {
    const Project& project = context_.editor.project();
    std::error_code ec;
    const fs::path from = m.folder / pathFromUtf8(sample.path);
    const fs::path to = project.assetsDir() / "Samples" / pathFromUtf8(m.displayName) / pathFromUtf8(sample.name);
    if (!fs::is_directory(from, ec)) {
        logError("{}", trf("Sample not found: {}", pathToUtf8(from)));
        return;
    }
    if (fs::exists(to, ec)) {
        logWarn("{}", trf("{} is already imported: delete it first to import it again.", pathToUtf8(to.lexically_relative(project.root))));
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
            const fs::path target = project.root / "Packages" / entry.path().filename();
            if (fs::exists(target, ec)) {
                logWarn("{}", trf("The package {} of the sample is in the project already: it stays as it is.", pathToUtf8(entry.path().filename())));
                continue;
            }
            fs::create_directories(target.parent_path(), ec);
            fs::rename(entry.path(), target, ec);
            if (!ec) logInfo("{}", trf("The sample's package {} is in Packages/ (build it in the Package Manager).", pathToUtf8(entry.path().filename())));
        }
        fs::remove_all(to / "Packages", ec);
        PackageCatalog::instance().scanProject(project.root);
    }
    // ... and sounds and audio events go into the project's Audio/ folder (the sound project), next to its own (a file
    // that is there already stays: its .meta keeps the ids the sample's events name)
    if (fs::is_directory(to / "Audio", ec)) {
        const fs::path audio = project.audioDir();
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
    // ... and what it needs in the project's settings is added to them (names of actions, tags, ...); what the project has stays
    if (fs::is_directory(to / ProjectSettings::kFolder, ec)) {
        ProjectSettings& settings = context_.editor.projectSettings();
        std::string sections;
        for (const auto& entry : fs::directory_iterator(to / ProjectSettings::kFolder, ec)) {
            if (entry.path().extension() != ".json") continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const json wanted = json::parse(in, nullptr, false, true);
            if (!wanted.is_object()) {
                logWarn("{}", trf("The sample's settings cannot be read: {}", pathToUtf8(entry.path().filename())));
                continue;
            }
            const std::string name = pathToUtf8(entry.path().stem());
            json& section = settings.section(name);
            const json before = section;
            addMissingSettings(section, wanted);
            if (section != before) sections += (sections.empty() ? "" : ", ") + name;
        }
        ec.clear();
        fs::remove_all(to / ProjectSettings::kFolder, ec);
        if (!sections.empty()) {
            context_.editor.saveProjectSettings();
            logInfo("{}", trf("Added what the sample needs to Project Settings: {}", sections));
        }
    }
    logInfo("{}", trf("Sample imported: {}", pathToUtf8(to.lexically_relative(project.root))));
    context_.editor.refreshAssets();
    // its scripts compile with the game: without the packages they use, the whole game would stop compiling
    std::vector<std::string> uses = sample.packages;
    uses.insert(uses.begin(), m.id);
    bool enabled = false;
    for (const std::string& id : uses) {
        if (context_.editor.packages().enabled(id)) continue;
        if (!PackageCatalog::instance().find(id)) {
            logWarn("{}", trf("The sample needs the package {}, which is not installed.", id));
            continue;
        }
        host_.setEnabled(id, true);
        enabled = true;
    }
    if (enabled) host_.reloadAndBuildLater();
    else context_.editor.buildScripts();
    host_.showFolder(to);
}

std::string PackageManagerPanel::registryUrl() const {
    const std::string& registry = context_.editor.projectSettings().packages.registry;
    return registry.empty() ? std::string(kDefaultPackageRegistry) : registry;
}

void PackageManagerPanel::fetchRegistry() {
    const std::string url = registryUrl();
    if (url.empty() || indexState_ == 1) return;
    if (indexThread_.joinable()) indexThread_.join();
    indexState_ = 1;
    {
        std::lock_guard lock(mutex_);
        indexStatus_ = tr("Loading...");
    }
    indexThread_ = std::thread([this, url] {
        std::string out;
        int rc = GitClient::exec("curl -fsSL --connect-timeout 5 --max-time 20 " + GitClient::quote(url), out);
        const json j = rc == 0 ? json::parse(out, nullptr, false) : json();
        PackageRegistryIndex index;
        std::string error;
        std::vector<std::string> warnings;
        const bool ok = rc == 0 && !j.is_discarded() && PackageRegistryIndex::parse(j, index, &error, &warnings);
        for (const std::string& w : warnings) logWarn("{}: {}", url, w);
        std::lock_guard lock(mutex_);
        if (rc != 0) indexStatus_ = "curl: " + out.substr(0, 200);
        else if (!ok) indexStatus_ = error.empty() ? std::string("not JSON") : error;
        else indexStatus_.clear();
        index_ = ok ? std::move(index) : PackageRegistryIndex{};
        revokedKeysLoaded_ = ok;
        loadedFrom_ = url;
        indexState_ = 2;
    });
}

bool PackageManagerPanel::registryReady() {
    if (indexState_ == 0 || (indexState_ == 2 && loadedFrom_ != registryUrl())) fetchRegistry();  // first use, another URL
    return indexState_ != 1;
}

PackageManagerPanel::RegistryAnswer PackageManagerPanel::registry() {
    std::lock_guard lock(mutex_);
    return {index_, loadedFrom_, indexStatus_};
}

// ---- revoked signing keys

namespace {
// {"<registry url>": [{"key", "date", "reason"}]}
fs::path revokedKeysFile(const fs::path& userDir) { return userDir / "revoked-keys.json"; }

json readRevokedKeys(const fs::path& userDir) {
    json j;
    return scene::readJson(revokedKeysFile(userDir), j) && j.is_object() ? j : json::object();
}
}  // namespace

void PackageManagerPanel::useRevokedKeys() {
    const json all = readRevokedKeys(context_.options.userDir);
    auto it = all.find(registryUrl());
    PackageCatalog::instance().setRevokedKeys(it != all.end() ? parseRevokedPackageKeys(*it) : RevokedPackageKeys{});
}

std::vector<std::string> PackageManagerPanel::revokedPackageWarnings() const {
    std::vector<std::string> warnings;
    const PackageCatalog& catalog = PackageCatalog::instance();
    for (const PackageManifest& m : catalog.packages()) {
        if (m.source != PackageSource::Project || ((m.nativeRuntime || m.nativeEditor) && context_.editor.packages().enabled(m.id))) continue;  // loading them warns
        if (const RevokedPackageKey* key = findRevokedPackageKey(catalog.revokedKeys(), packageSignatureKey(m.folder)))
            warnings.push_back("package " + m.id + ": its signing key is not trusted any more: " + revokedPackageKeyText(*key));
    }
    return warnings;
}

void PackageManagerPanel::checkRevokedKeys() {
    // only for projects with signed packages: the others need nothing from the network
    for (const PackageManifest& m : PackageCatalog::instance().packages())
        if (m.source == PackageSource::Project && !packageSignatureKey(m.folder).empty()) revokedKeysWanted_ = true;
}

void PackageManagerPanel::updateRevokedKeys() {
    if (!context_.project()) return;
    if (revokedKeysWanted_ && indexState_ != 1) {
        revokedKeysWanted_ = false;
        fetchRegistry();
        return;
    }
    if (!revokedKeysLoaded_ || indexState_ != 2) return;
    revokedKeysLoaded_ = false;
    RevokedPackageKeys keys;
    {
        std::lock_guard lock(mutex_);
        if (loadedFrom_ != registryUrl()) return;  // another project's
        keys = index_.revokedKeys;
    }
    PackageCatalog& catalog = PackageCatalog::instance();
    if (keys == catalog.revokedKeys()) return;
    json all = readRevokedKeys(context_.options.userDir);
    all[registryUrl()] = revokedPackageKeysJson(keys);
    const fs::path file = revokedKeysFile(context_.options.userDir);
    if (!scene::writeJson(file, all)) logWarn("{}", trf("Cannot write {}", pathToUtf8(file)));
    const RevokedPackageKeys before = catalog.revokedKeys();
    catalog.setRevokedKeys(keys);
    bool reload = false;
    for (const PackageManifest& m : catalog.packages()) {
        if (m.source != PackageSource::Project) continue;
        const std::string signedWith = packageSignatureKey(m.folder);
        const RevokedPackageKey* key = findRevokedPackageKey(keys, signedWith);
        const bool native = (m.nativeRuntime || m.nativeEditor) && context_.editor.packages().enabled(m.id);
        if ((key != nullptr) == (findRevokedPackageKey(before, signedWith) != nullptr)) continue;
        reload |= native;  // its C++ stops now, or may run again
        if (key && !native) logError("{}", trf("The registry revoked the signing key of {} ({}). Update or remove the package.", m.id, revokedPackageKeyText(*key)));
        else if (key) logError("{}", trf("The registry revoked the signing key of {} ({}). Its C++ code is switched off: update or remove the package.", m.id, revokedPackageKeyText(*key)));
    }
    if (reload) host_.reloadLater();
}

bool PackageManagerPanel::installFromRegistry(const std::string& id, const std::string& version, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        logError("{}", why);
        return false;
    };
    if (!context_.project()) return fail(tr("Open a project first."));
    if (install_.state != 0) return fail(trf("{} is being installed: wait until it is done.", install_.id));
    RegistryPackage package;
    RevokedPackageKeys revoked;
    {
        std::lock_guard lock(mutex_);
        revoked = index_.revokedKeys;
        const RegistryPackage* found = index_.find(id);
        if (!found) return fail(trf("The registry has no package {} (load it first).", id));
        package = *found;
    }
    const RegistryVersion* v = version.empty() ? package.newestFor(kEngineVersion) : package.find(version);
    if (!v) return fail(version.empty() ? trf("No version of {} works with engine {}.", id, kEngineVersion) : trf("{} has no version {}.", id, version));
    if (const RevokedPackageKey* key = findRevokedPackageKey(revoked, package.publicKey))
        return fail(trf("The signing key of {} is not trusted any more ({}): not installed.", id, revokedPackageKeyText(*key)));
    // a package installed with a key keeps it: an update signed by someone else is refused, unless the registry revoked
    // the old key (its owner signs with a new one)
    for (const PackageRef& ref : context_.editor.projectSettings().packages.installed)
        if (ref.id == id && !ref.publicKey.empty() && ref.publicKey != package.publicKey && !findRevokedPackageKey(revoked, ref.publicKey))
            return fail(trf("The registry lists another signing key for {} than the one it was installed with: not updated. Remove the package to install it with the new key.", id));
    if (!v->git.empty()) {  // an older index: a git repository and a tag
        addFromGit(v->tag.empty() ? v->git : v->git + "#" + v->tag);
        return true;
    }
    if (install_.thread.joinable()) install_.thread.join();
    Install& job = install_;
    job.id = id;
    job.version = v->version;
    job.publicKey = package.publicKey;
    job.ok = false;
    job.folder.clear();
    job.work = context_.editor.project().libraryDir() / "PackageDownloads" / pathFromUtf8(id + "-" + v->version);
    job.status = trf("Downloading {} {}...", id, v->version);
    job.state = 1;
    logInfo("{}", job.status);
    job.thread = std::thread([this, url = v->url, sha = v->sha256, revoked = std::move(revoked)] {
        Install& j = install_;
        auto done = [&](bool ok, const std::string& status) {
            j.ok = ok;
            j.status = status;
            j.state = 2;
        };
        std::error_code ec;
        fs::remove_all(j.work, ec);
        fs::create_directories(j.work / "unpacked", ec);
        const fs::path archive = j.work / "package.tar.gz";
        std::string out;
        if (GitClient::exec("curl -fsSL --max-time 600 -o " + GitClient::quote(pathToUtf8(archive)) + " " + GitClient::quote(url), out) != 0)
            return done(false, "curl: " + out.substr(0, 300));
        const std::string actual = sha256File(archive);
        if (actual != sha) return done(false, trf("The download of {} does not match the registry (SHA-256 {}, expected {}): not installed.", j.id, actual, sha));
        // no links in the archive: they could point outside the folder (tar refuses absolute paths and '..' itself)
        if (GitClient::exec(tarCommand() + " -tvzf " + GitClient::quote(pathToUtf8(archive)), out) != 0) return done(false, "tar: " + out.substr(0, 300));
        for (size_t line = 0; line < out.size();) {
            const size_t end = std::min(out.find('\n', line), out.size());
            if (end > line && (out[line] == 'l' || out[line] == 'h')) return done(false, trf("The archive of {} contains links: not installed.", j.id));
            line = end + 1;
        }
        if (GitClient::exec(tarCommand() + " -xzf " + GitClient::quote(pathToUtf8(archive)) + " -C " + GitClient::quote(pathToUtf8(j.work / "unpacked")), out) != 0)
            return done(false, "tar: " + out.substr(0, 300));
        fs::path folder = j.work / "unpacked";
        if (!fs::exists(folder / "package.json", ec)) {  // or in one top folder
            std::vector<fs::path> dirs;
            for (const auto& e : fs::directory_iterator(folder, ec))
                if (e.is_directory()) dirs.push_back(e.path());
            if (dirs.size() == 1 && fs::exists(dirs[0] / "package.json", ec)) folder = dirs[0];
            else return done(false, trf("The archive of {} has no package.json.", j.id));
        }
        PackageManifest m;
        std::string why;
        if (!PackageManifest::load(folder, m, &why)) return done(false, why);
        if (m.id != j.id || m.version != j.version) return done(false, trf("The archive holds {} {}, not {} {}: not installed.", m.id, m.version, j.id, j.version));
        const PackageSignatureCheck check = verifyPackageSignature(folder, j.publicKey, revoked);
        if (check.status == PackageSignatureStatus::Revoked)
            return done(false, trf("The signing key of {} is not trusted any more ({}): not installed.", j.id, check.error));
        if (!j.publicKey.empty() && check.status != PackageSignatureStatus::Valid)
            return done(false, trf("{} {} is not signed by its publisher ({}): not installed.", j.id, j.version,
                                   check.status == PackageSignatureStatus::Unsigned ? std::string(tr("no signature")) : check.error));
        j.folder = folder;
        done(true, trf("{} {} downloaded and checked.", j.id, j.version));
    });
    return true;
}

void PackageManagerPanel::updateInstall() {
    const Project& project = context_.editor.project();
    if (!indexWaiters_.empty() && indexState_ != 1) {
        auto waiters = std::move(indexWaiters_);
        indexWaiters_.clear();
        for (auto& w : waiters) w();
    }
    if (bool ok = false; vendor_.finished(ok, vendorStatus_)) {
        vendorStatusId_ = vendor_.packageId();
        vendorOk_ = ok;
        if (ok) logInfo("{}", vendorStatus_);
        else logError("{}", vendorStatus_);
    }
    Install& job = install_;
    if (job.state != 2 || context_.build.packages.job.running()) return;  // a build may be reading the version that is replaced
    if (job.thread.joinable()) job.thread.join();
    std::error_code ec;
    const bool ok = [&] {
        if (!job.ok) return false;
        const fs::path target = project.packagesDir() / pathFromUtf8(job.id);
        if (fs::exists(target, ec)) {  // an update: the old version goes to the recycle bin
            std::string error;
            if (!moveToTrash(target, &error)) {
                job.status = trf("Cannot replace {}: {} (its library may be in use: disable the package, restart the editor and update again).",
                                 pathToUtf8(target), error);
                return false;
            }
        }
        fs::create_directories(project.packagesDir(), ec);
        // git must keep the signed files byte for byte: other line endings (autocrlf on Windows) would break the signature
        if (const fs::path attributes = project.packagesDir() / ".gitattributes"; !fs::exists(attributes, ec))
            std::ofstream(attributes, std::ios::binary) << "# Packages are signed: git must not change their line endings\n* -text\n";
        ec.clear();
        fs::rename(job.folder, target, ec);
        if (ec) {  // another volume
            ec.clear();
            fs::copy(job.folder, target, fs::copy_options::recursive, ec);
        }
        if (!fs::exists(target / "package.json", ec)) {
            job.status = trf("Cannot move {} into {}.", job.id, pathToUtf8(project.packagesDir()));
            return false;
        }
        host_.clearBuild(job.id);
        auto& refs = context_.editor.projectSettings().packages.installed;
        refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const PackageRef& r) { return r.id == job.id; }), refs.end());
        refs.push_back({job.id, "registry:" + job.id + "@" + job.version, job.publicKey});
        context_.editor.saveProjectSettings();
        job.status = trf("Package installed: {} {}", job.id, job.version);
        return true;
    }();
    fs::remove_all(job.work, ec);
    job.ok = ok;
    job.state = 0;
    if (ok) {
        logInfo("{}", job.status);
        selected_ = "pkg:" + job.id;
        PackageCatalog::instance().forgetSignatures();
        packagesChanged();
    } else {
        logError("{}", job.status);
    }
    auto waiters = std::move(job.waiters);
    job.waiters.clear();
    for (auto& w : waiters) w(ok, job.status);
}

// ============================================================================ window

void PackageManagerPanel::draw() {
    ImGui::SetNextWindowSize(ImVec2(940, 600), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Package Manager", "PackageManager").c_str(), &context_.editor.windowOpen("PackageManager"))) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // installing / removing packages: actions with a confirmation
    // toolbar
    if (ui::button(tr("+ Add"))) ImGui::OpenPopup("add");
    if (ImGui::BeginPopup("add")) {
        if (ImGui::MenuItem(tr("Package from git URL..."))) host_.askUrl();
        if (ImGui::MenuItem(tr("Package from folder..."))) host_.askFolder();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    static char filter[64] = {};
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##filter", tr("search"), filter, sizeof(filter));
    if (git_.busy()) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "git %s...", git_.currentLabel().c_str());
    } else if (context_.build.packages.job.running()) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "%s", tr("Building C++ of packages..."));
    } else if (install_.state != 0) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "%s", trf("Downloading {}...", install_.id).c_str());
    } else if (context_.play.running()) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "%s", tr("Changes stop play mode."));
    }

    const std::string f = lower(filter);
    auto matches = [&](const std::string& a, const std::string& b) { return f.empty() || lower(a).find(f) != std::string::npos || lower(b).find(f) != std::string::npos; };
    const std::vector<ProjectPackage> packages = projectPackages(context_.editor.project());
    const PackageCatalog& catalog = PackageCatalog::instance();

    auto row = [&](const PackageManifest& m) {
        const bool on = context_.editor.packages().enabled(m.id);
        ImGui::PushID(m.id.c_str());
        bool check = on;
        ImGui::BeginDisabled(m.required);
        if (ImGui::Checkbox("##on", &check)) host_.setEnabled(m.id, check);
        ImGui::EndDisabled();
        if (m.required && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Required: the engine needs it."));
        ImGui::SameLine();
        const std::string key = "pkg:" + m.id;
        if (ImGui::Selectable(m.displayName.c_str(), selected_ == key)) selected_ = key;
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
            if (ImGui::Selectable(p.id.c_str(), selected_ == "missing:" + p.id)) selected_ = "missing:" + p.id;
            ImGui::PopID();
        }

        ImGui::SeparatorText(tr("Registry"));
        registryReady();  // loads it when the window opens first and for another URL
        std::string registry = context_.editor.projectSettings().packages.registry;
        char buf[512] = {};
        std::strncpy(buf, registry.c_str(), sizeof(buf) - 1);
        ImGui::SetNextItemWidth(-60);
        if (ImGui::InputTextWithHint("##registry", kDefaultPackageRegistry, buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
            context_.editor.projectSettings().packages.registry = buf;
            context_.editor.saveProjectSettings();
            fetchRegistry();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("The package registry: a JSON list of packages (index.json). Empty: the engine's public registry, free packages from GitHub."));
        ImGui::SameLine();
        ImGui::BeginDisabled(indexState_ == 1);
        if (ui::button(tr("Load"))) fetchRegistry();
        ImGui::EndDisabled();
        std::lock_guard lock(mutex_);
        if (!indexStatus_.empty()) ImGui::TextColored(indexState_ == 1 ? kYellow : kRed, "%s", indexStatus_.c_str());
        else if (indexState_ == 2 && index_.packages.empty()) ui::hint(tr("The registry has no packages yet."));
        std::vector<const RegistryPackage*> listed;
        for (const RegistryPackage& r : index_.packages)
            if (matches(r.displayName, r.id) || std::any_of(r.keywords.begin(), r.keywords.end(), [&](const std::string& k) { return matches(k, k); }))
                listed.push_back(&r);
        std::sort(listed.begin(), listed.end(), [](auto* a, auto* b) { return a->category != b->category ? a->category < b->category : a->displayName < b->displayName; });
        std::string registryCategory;
        for (const RegistryPackage* r : listed) {
            if (r->category != registryCategory) {
                registryCategory = r->category;
                ImGui::TextDisabled("%s", tr(registryCategory.c_str()));
            }
            const PackageManifest* installed = catalog.find(r->id);
            const RegistryVersion* newest = r->newestFor(kEngineVersion);
            const RevokedPackageKey* revoked = findRevokedPackageKey(index_.revokedKeys, r->publicKey);
            const bool update = !revoked && installed && newest && versionNewer(newest->version, installed->version);
            ImGui::PushID(r->id.c_str());
            ImGui::TextColored(revoked ? kRed : update ? kYellow : installed ? kGreen : kGrey, "%s", revoked ? "!" : update ? "^" : installed ? "*" : "+");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", revoked ? tr("Its signing key was revoked") : update ? trf("Update: {}", newest->version).c_str() : installed ? tr("Installed") : tr("Not installed"));
            ImGui::SameLine();
            if (ImGui::Selectable(r->displayName.c_str(), selected_ == "reg:" + r->id)) {
                selected_ = "reg:" + r->id;
                versionChoice_.clear();
            }
            ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 50);
            ImGui::TextDisabled("%s", newest ? newest->version.c_str() : "-");
            ImGui::PopID();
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
    const size_t colon = selected_.find(':');
    const std::string kind = colon == std::string::npos ? std::string() : selected_.substr(0, colon + 1);
    const std::string id = colon == std::string::npos ? std::string() : selected_.substr(colon + 1);
    if (kind == "pkg:") {
        if (const PackageManifest* found = catalog.find(id)) {
            const PackageManifest& m = *found;
            const bool on = context_.editor.packages().enabled(m.id);
            const bool project = m.source == PackageSource::Project;
            ImGui::Text("%s", m.displayName.c_str());
            ImGui::TextColored(on ? kGreen : kGrey, "%s", m.required ? tr("Required") : on ? tr("Enabled") : tr("Disabled"));
            ImGui::SameLine();
            ImGui::TextDisabled("%s", project ? tr("project package") : tr("engine package"));
            ImGui::Separator();
            ImGui::TextWrapped("%s", tr(m.description.c_str()));
            ImGui::Spacing();
            // the registry's entry of a project package: its manual online, a newer version
            std::string documentation;
            const RegistryVersion* newer = nullptr;
            if (project) {
                std::lock_guard lock(mutex_);
                if (const RegistryPackage* r = index_.find(m.id)) {
                    documentation = r->documentation.empty() ? r->repository : r->documentation;
                    newer = r->newestFor(kEngineVersion);
                    if (newer && (!versionNewer(newer->version, m.version) || findRevokedPackageKey(index_.revokedKeys, r->publicKey))) newer = nullptr;
                }
            }
            if (ui::button(tr("Documentation"))) {
                std::error_code dec;
                const fs::path manual = m.folder / "Documentation~" / "en" / "index.md";
                if (!project) host_.openDocumentation("packages/" + m.id + "/index.html");
                else if (!documentation.empty()) openUrl(documentation);
                else if (fs::exists(manual, dec)) openInScriptEditor(context_.settings.scriptEditor, context_.editor.project().root, manual);
                else logWarn("{}", trf("{} has no manual (Documentation~/en/index.md).", m.displayName));
            }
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
                if (!context_.editor.packages().enabled(other.id)) continue;
                for (const PackageDependency& d : other.dependencies)
                    if (d.id == m.id && !d.optional) usedBy += (usedBy.empty() ? "" : ", ") + other.displayName;
            }
            field(tr("Needed by"), usedBy);
            std::string code;
            if (m.nativeRuntime) code += "C++ (runtime)";
            if (m.nativeEditor) code += std::string(code.empty() ? "" : ", ") + "C++ (editor)";
            for (const std::string& a : m.managed) code += (code.empty() ? "" : ", ") + a + ".dll";
            field(tr("Code"), code);
            if (!m.vendorFiles.empty()) drawVendorFiles(m);
            if (project) {
                const PackageSignatureCheck& sig = PackageCatalog::instance().signature(m);
                ImGui::TextDisabled("%s", tr("Signature"));
                ImGui::SameLine(120);
                if (sig.status == PackageSignatureStatus::Valid) ImGui::TextColored(kGreen, "%s", trf("signed ({})", sig.publicKey.substr(0, 24) + "...").c_str());
                else if (sig.status == PackageSignatureStatus::Invalid) ImGui::TextColored(kRed, "%s", trf("invalid: {}", sig.error).c_str());
                else if (sig.status == PackageSignatureStatus::Revoked) ImGui::TextColored(kRed, "%s", tr("signed with a revoked key"));
                else ImGui::TextColored(context_.editor.projectSettings().packages.requireSigned ? kRed : kGrey, "%s", tr("not signed"));
                if ((sig.status == PackageSignatureStatus::Valid || sig.status == PackageSignatureStatus::Revoked) && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", sig.publicKey.c_str());
                if (sig.status == PackageSignatureStatus::Revoked) {
                    ImGui::TextWrapped("%s", sig.error.c_str());
                    ui::hint(m.nativeRuntime || m.nativeEditor ? tr("Its C++ libraries are not loaded: someone else may have signed these files. Update or remove the package.")
                                                               : tr("Someone else may have signed these files. Update or remove the package."));
                }
                if (sig.status == PackageSignatureStatus::Invalid && (m.nativeRuntime || m.nativeEditor))
                    ui::hint(tr("Its C++ libraries are not loaded: the files differ from what the publisher signed."));
            }

            // native code of a project package: built by the editor
            if (host_.hasNativeSource(m)) {
                ImGui::Spacing();
                const bool outdated = host_.outdated(m);
                ImGui::TextColored(outdated ? kYellow : kGreen, "%s", outdated ? tr("C++ code changed: not built yet") : tr("C++ code built"));
                ImGui::SameLine();
                ImGui::BeginDisabled(context_.build.packages.job.running());
                if (ui::smallButton(tr("Build"))) host_.build({m.id});
                ImGui::EndDisabled();
                ui::hint(tr("Native/ is compiled against the engine's SDK into Library/PackageBuilds (no engine source needed)."));
            }

            // samples
            if (!m.samples.empty()) {
                ImGui::SeparatorText(tr("Samples"));
                for (const PackageSample& sample : m.samples) {
                    ImGui::PushID(sample.path.c_str());
                    ImGui::BeginDisabled(!context_.project());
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
                if (on && ui::button(tr("Disable"), ui::Icon::None, nullptr, false, 140)) host_.setEnabled(m.id, false);
                if (!on && ui::button(tr("Enable"), ui::Icon::None, nullptr, false, 140)) host_.setEnabled(m.id, true);
                ImGui::SameLine();
            }
            if (project) {
                ImGui::BeginDisabled(git_.busy());
                bool fromGit = false;
                for (const ProjectPackage& p : packages)
                    if (p.id == m.id && p.source.rfind("git+", 0) == 0) fromGit = true;
                if (fromGit && ui::button(tr("Update (git pull)"), ui::Icon::None, nullptr, false, 140)) update(m.id);
                if (fromGit) ImGui::SameLine();
                if (newer) {
                    ImGui::BeginDisabled(install_.state != 0);
                    if (ui::button(trf("Update to {}", newer->version).c_str(), ui::Icon::None, nullptr, false, 140)) installFromRegistry(m.id, newer->version);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                }
                if (ui::button(tr("Remove..."), ui::Icon::None, nullptr, false, 140)) ImGui::OpenPopup("##removePackage");
                bool confirmed = false;
                if (ImGui::BeginPopup("##removePackage")) {  // the package's folder goes too, and Ctrl+Z does not bring it back
                    ImGui::TextUnformatted(trf("Remove {}? Its folder is moved to the recycle bin.", m.displayName).c_str());
                    confirmed = ui::button(tr("Remove"));
                    ImGui::SameLine();
                    if (ui::button(tr("Cancel")) || confirmed) ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                }
                ImGui::EndDisabled();
                if (confirmed) {
                    host_.closeWindows([this, removed = m.id] { remove(removed); });
                    ImGui::EndChild();
                    ImGui::End();
                    return;  // the manifest may be gone now
                }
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
            if (ui::button(tr("Restore"), ui::Icon::None, nullptr, false, 140)) update(p.id);
            ImGui::SameLine();
            if (ui::button(tr("Remove"), ui::Icon::None, nullptr, false, 140)) remove(p.id);
            ImGui::EndDisabled();
        }
    } else if (kind == "reg:") {
        drawRegistryDetails(id);
    } else {
        ImGui::TextWrapped("%s", tr("Everything the engine does beyond its core is a package: networking, physics, rendering, scripting, editor tools. Engine packages ship with the engine; project packages are installed into Packages/ from git, a folder or a registry. A package may bring C# (compiled with the game), C++ (built by the editor against the engine's SDK), a manual and samples."));
    }
    ImGui::EndChild();
    ImGui::End();
}

void PackageManagerPanel::drawVendorFiles(const PackageManifest& m) {
    const VendorFiles& files = m.vendorFiles;
    ImGui::Spacing();
    ImGui::SeparatorText(tr("Vendor files"));
    ImGui::TextWrapped("%s %s", files.name.c_str(), files.version.c_str());
    const bool installed = vendorFilesInstalled(m.id, files);
    ImGui::TextColored(installed ? kGreen : kYellow, "%s", installed ? tr("Installed on this computer") : tr("Not installed: the package cannot work without them"));
    if (vendorStatusId_ == m.id && !vendorOk_) {
        ImGui::PushStyleColor(ImGuiCol_Text, kRed);
        ImGui::TextWrapped("%s", vendorStatus_.c_str());
        ImGui::PopStyleColor();
    }
    if (vendorStatusId_ == m.id && vendorOk_) ImGui::TextColored(kYellow, "%s", tr("Restart the editor to use them here. Game builds have them from now on."));
    if (!files.platforms.empty()) {
        std::string list;
        for (const std::string& p : files.platforms) list += (list.empty() ? "" : ", ") + p;
        ImGui::TextDisabled("%s", trf("For games on: {}", list).c_str());
    }
    ImGui::TextWrapped("%s", tr(files.terms.c_str()));
    if (ui::button(tr("Read the license"))) openUrl(files.license);
    if (vendor_.running() && vendor_.packageId() == m.id) {
        ImGui::ProgressBar(vendor_.progress(), ImVec2(-1, 0));
    } else if (!installed) {
        const std::string key = m.id + " " + files.version;
        bool accepted = vendorAccepted_ == key;
        if (ImGui::Checkbox(tr("I have read the license and accept it"), &accepted)) vendorAccepted_ = accepted ? key : std::string();
        ImGui::BeginDisabled(!accepted || vendor_.running());
        const std::string size = std::to_string((files.downloadSize() + 999999) / 1000000);
        if (ui::button(trf("Download ({} MB)", size).c_str(), ui::Icon::None, nullptr, false, 180) && vendor_.start(m.id, files)) vendorStatusId_.clear();
        ImGui::EndDisabled();
        ui::hint(tr("Downloaded from the vendor, checked and kept in your user folder: once for every project. The engine may not ship these files itself."));
    }
}

void PackageManagerPanel::drawRegistryDetails(const std::string& id) {
    auto field = [](const char* label, const std::string& value) {
        if (value.empty()) return;
        ImGui::TextDisabled("%s", label);
        ImGui::SameLine(120);
        ImGui::TextWrapped("%s", value.c_str());
    };
    RegistryPackage r;
    RevokedPackageKeys revoked;
    {
        std::lock_guard lock(mutex_);
        const RegistryPackage* found = index_.find(id);
        if (!found) return;
        r = *found;
        revoked = index_.revokedKeys;
    }
    const RevokedPackageKey* revokedKey = findRevokedPackageKey(revoked, r.publicKey);
    const PackageManifest* installed = PackageCatalog::instance().find(id);
    const RegistryVersion* newest = r.newestFor(kEngineVersion);
    if (versionChoice_.empty() || !r.find(versionChoice_)) versionChoice_ = newest ? newest->version : r.versions.front().version;
    const RegistryVersion* chosen = r.find(versionChoice_);

    ImGui::Text("%s", r.displayName.c_str());
    if (installed) ImGui::TextColored(kGreen, "%s", trf("Installed: {}", installed->version).c_str());
    else ImGui::TextColored(kGrey, "%s", tr("Not installed"));
    ImGui::Separator();
    ImGui::TextWrapped("%s", r.description.c_str());
    ImGui::Spacing();
    const std::string manual = r.documentation.empty() ? r.repository : r.documentation;
    ImGui::BeginDisabled(manual.empty());
    if (ui::button(tr("Documentation"))) openUrl(manual);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(r.repository.empty());
    if (ui::button(tr("Repository"))) openUrl(r.repository);
    ImGui::EndDisabled();
    ImGui::Spacing();
    field(tr("Id"), r.id);
    field(tr("Author"), r.author);
    field(tr("Category"), tr(r.category.c_str()));
    field(tr("License"), r.license);
    std::string keywords;
    for (const std::string& k : r.keywords) keywords += (keywords.empty() ? "" : ", ") + k;
    field(tr("Keywords"), keywords);
    field(tr("Signed by"), r.publicKey.empty() ? std::string(tr("nobody (the registry does not check this package's files)")) : r.publicKey);
    if (revokedKey) {
        ImGui::PushStyleColor(ImGuiCol_Text, kRed);
        ImGui::TextWrapped("%s", trf("This key is not trusted any more: {}. The package can be installed again when its author signs it with a new key.", revokedPackageKeyText(*revokedKey)).c_str());
        ImGui::PopStyleColor();
    }

    // versions: the newest one for this engine is picked; older ones stay installable
    ImGui::TextDisabled("%s", tr("Version"));
    ImGui::SameLine(120);
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo("##version", versionChoice_.c_str())) {
        for (const RegistryVersion& v : r.versions) {
            const bool works = v.engine.empty() || versionMatches(kEngineVersion, v.engine);
            const std::string label = v.version + (works ? "" : std::string("  (") + tr("another engine") + ")");
            if (ImGui::Selectable(label.c_str(), v.version == versionChoice_)) versionChoice_ = v.version;
        }
        ImGui::EndCombo();
    }
    if (chosen) {
        field(tr("Engine"), chosen->engine.empty() ? std::string(tr("any")) : chosen->engine);
        if (!chosen->engine.empty() && !versionMatches(kEngineVersion, chosen->engine))
            ImGui::TextColored(kYellow, "%s", trf("Made for engine {}; this is {}.", chosen->engine, kEngineVersion).c_str());
        field(tr("Download"), chosen->url.empty() ? chosen->git + (chosen->tag.empty() ? "" : "#" + chosen->tag) : chosen->url);
    }
    for (const PackageRef& ref : context_.editor.projectSettings().packages.installed)
        if (ref.id == id && !ref.publicKey.empty() && ref.publicKey != r.publicKey && findRevokedPackageKey(revoked, ref.publicKey))
            ImGui::TextWrapped("%s", tr("The key this package was installed with was revoked. Its author signs with a new one now: an update takes it over."));
        else if (ref.id == id && !ref.publicKey.empty() && ref.publicKey != r.publicKey)
            ImGui::TextColored(kRed, "%s", tr("The registry now lists another signing key than the one this package was installed with: it is not updated from here."));

    ImGui::Spacing();
    ImGui::Separator();
    const bool busy = install_.state != 0 || git_.busy();
    if (busy) {
        ImGui::TextColored(kYellow, "%s", install_.state != 0 ? trf("Installing {}...", install_.id).c_str() : tr("git is busy..."));
    } else if (chosen) {
        ImGui::BeginDisabled(!context_.project() || revokedKey || (installed && installed->version == chosen->version));
        const std::string label = !installed ? std::string(tr("Install"))
                                  : installed->version == chosen->version ? std::string(tr("Installed"))
                                  : versionNewer(chosen->version, installed->version) ? trf("Update to {}", chosen->version)
                                                                                     : trf("Install {} instead", chosen->version);
        if (ui::button(label.c_str(), ui::Icon::None, nullptr, false, 180)) installFromRegistry(id, chosen->version);
        ImGui::EndDisabled();
    }
    if (install_.state == 0 && install_.id == id && !install_.status.empty())
        ImGui::TextColored(install_.ok ? kGreen : kRed, "%s", install_.status.c_str());
    ui::hint(tr("The archive comes from the Releases of the package's repository. Its SHA-256 and the publisher's signature are checked before it goes into Packages/."));

}

}  // namespace me::editor

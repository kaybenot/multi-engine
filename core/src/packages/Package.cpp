#include "me/packages/Package.h"
#include "me/core/EngineVersion.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <functional>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "me/core/Log.h"
#include "me/runtime/ProjectSettings.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <dlfcn.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace me {
namespace fs = std::filesystem;
using nlohmann::json;

// ============================================================================ versions

bool Version::parse(std::string_view text, Version& out) {
    out = Version{};
    const size_t end = text.find_first_of("-+");
    if (end != std::string_view::npos) text = text.substr(0, end);
    int* parts[3] = {&out.major, &out.minor, &out.patch};
    size_t i = 0;
    for (int part = 0; part < 3; ++part) {
        if (i >= text.size()) return part > 0;
        const char* first = text.data() + i;
        const char* last = text.data() + text.size();
        auto [ptr, ec] = std::from_chars(first, last, *parts[part]);
        if (ec != std::errc() || ptr == first || *parts[part] < 0) return false;
        i = static_cast<size_t>(ptr - text.data());
        if (i < text.size()) {
            if (text[i] != '.' || part == 2) return false;
            ++i;
        }
    }
    return true;
}

std::string Version::toString() const { return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch); }

bool versionMatches(std::string_view version, std::string_view range) {
    while (!range.empty() && range.front() == ' ') range.remove_prefix(1);
    while (!range.empty() && range.back() == ' ') range.remove_suffix(1);
    if (range.empty() || range == "*") return true;
    Version v, r;
    if (!Version::parse(version, v)) return false;
    char op = '>';
    if (range.starts_with(">=")) range.remove_prefix(2);
    else if (range.front() == '^' || range.front() == '~' || range.front() == '=') {
        op = range.front();
        range.remove_prefix(1);
    }
    if (!Version::parse(range, r)) return false;
    switch (op) {
        case '=': return v == r;
        case '~': return v >= r && v.major == r.major && v.minor == r.minor;
        case '^':
            if (v < r) return false;
            if (r.major > 0) return v.major == r.major;
            return v.major == 0 && v.minor == r.minor;  // 0.x: minor versions may break the API
        default: return v >= r;
    }
}

// ============================================================================ manifest

namespace {

uint32_t parseContexts(const json& j) {
    uint32_t contexts = 0;
    if (!j.is_array()) return 0;
    for (const auto& c : j) {
        if (!c.is_string()) continue;
        const std::string s = c.get<std::string>();
        if (s == "server") contexts |= kContextServer;
        else if (s == "client") contexts |= kContextClient;
        else if (s == "editor") contexts |= kContextEditor;
    }
    return contexts;
}

}  // namespace

bool PackageManifest::fromJson(const json& j, PackageManifest& out, std::string* error) {
    if (!j.is_object() || !j.contains("id") || !j["id"].is_string() || j["id"].get<std::string>().empty()) {
        if (error) *error = "package.json needs an \"id\"";
        return false;
    }
    const fs::path folder = out.folder;
    const PackageSource source = out.source;
    out = PackageManifest{};
    out.folder = folder;
    out.source = source;
    out.id = j["id"].get<std::string>();
    // "name" was the field of engine 0.3's module.json
    out.displayName = j.value("displayName", j.value("name", out.id));
    out.version = j.value("version", "0.0.0");
    out.engine = j.value("engine", "");
    out.description = j.value("description", "");
    out.category = j.value("category", "Other");
    out.author = j.value("author", "");
    out.license = j.value("license", "");
    out.url = j.value("url", "");
    out.required = j.value("required", false);
    out.enabledByDefault = out.required || j.value("enabledByDefault", true);
    // dependencies: {"me.netcode": "^0.4.0"} or (older) ["me.netcode"]
    if (auto it = j.find("dependencies"); it != j.end()) {
        if (it->is_object()) {
            for (const auto& [id, range] : it->items()) out.dependencies.push_back({id, range.is_string() ? range.get<std::string>() : "", false});
        } else if (it->is_array()) {
            for (const auto& d : *it)
                if (d.is_string()) out.dependencies.push_back({d.get<std::string>(), "", false});
        }
    }
    if (auto it = j.find("optionalDependencies"); it != j.end() && it->is_object())
        for (const auto& [id, range] : it->items()) out.dependencies.push_back({id, range.is_string() ? range.get<std::string>() : "", true});
    if (auto it = j.find("editorDependencies"); it != j.end() && it->is_object())
        for (const auto& [id, range] : it->items()) out.dependencies.push_back({id, range.is_string() ? range.get<std::string>() : "", true, true});
    // packages without "contexts" (C# packages of engine 0.3) run everywhere
    out.contexts = j.contains("contexts") ? parseContexts(j["contexts"]) : (kContextServer | kContextClient | kContextEditor);
    if (auto it = j.find("native"); it != j.end() && it->is_array())
        for (const auto& n : *it) {
            if (!n.is_string()) continue;
            if (n == "runtime") out.nativeRuntime = true;
            else if (n == "editor") out.nativeEditor = true;
        }
    if (auto it = j.find("managed"); it != j.end() && it->is_array())
        for (const auto& m : *it)
            if (m.is_string()) out.managed.push_back(m.get<std::string>());
    if (auto it = j.find("libraries"); it != j.end() && it->is_array())
        for (const auto& m : *it)
            if (m.is_string()) out.libraries.push_back(m.get<std::string>());
    if (auto it = j.find("platforms"); it != j.end() && it->is_array())
        for (const auto& p : *it)
            if (p.is_string()) out.platforms.push_back(p.get<std::string>());
    if (auto it = j.find("vendorFiles"); it != j.end() && !VendorFiles::fromJson(*it, out.vendorFiles, error)) return false;
    if (auto it = j.find("samples"); it != j.end() && it->is_array())
        for (const auto& s : *it) {
            if (!s.is_object() || !s.contains("path")) continue;
            PackageSample sample;
            sample.path = s.value("path", "");
            sample.name = s.value("displayName", sample.path);
            sample.description = s.value("description", "");
            if (const auto uses = s.find("packages"); uses != s.end() && uses->is_array())
                for (const auto& p : *uses)
                    if (p.is_string()) sample.packages.push_back(p.get<std::string>());
            out.samples.push_back(std::move(sample));
        }
    return true;
}

json PackageManifest::toJson() const {
    json contextsJson = json::array();
    if (contexts & kContextServer) contextsJson.push_back("server");
    if (contexts & kContextClient) contextsJson.push_back("client");
    if (contexts & kContextEditor) contextsJson.push_back("editor");
    json deps = json::object(), optional = json::object(), editorOnly = json::object();
    for (const PackageDependency& d : dependencies) (d.editorOnly ? editorOnly : d.optional ? optional : deps)[d.id] = d.version;
    json nativeJson = json::array();
    if (nativeRuntime) nativeJson.push_back("runtime");
    if (nativeEditor) nativeJson.push_back("editor");
    json samplesJson = json::array();
    for (const PackageSample& s : samples) {
        samplesJson.push_back({{"displayName", s.name}, {"description", s.description}, {"path", s.path}});
        if (!s.packages.empty()) samplesJson.back()["packages"] = s.packages;
    }
    json j{{"id", id},
           {"displayName", displayName},
           {"version", version},
           {"engine", engine},
           {"description", description},
           {"category", category},
           {"author", author},
           {"license", license},
           {"url", url},
           {"dependencies", deps},
           {"contexts", contextsJson},
           {"required", required},
           {"enabledByDefault", enabledByDefault},
           {"native", nativeJson},
           {"managed", managed},
           {"libraries", libraries},
           {"samples", samplesJson}};
    if (!optional.empty()) j["optionalDependencies"] = optional;
    if (!editorOnly.empty()) j["editorDependencies"] = editorOnly;
    if (!platforms.empty()) j["platforms"] = platforms;
    if (!vendorFiles.empty()) j["vendorFiles"] = vendorFiles.toJson();
    return j;
}

bool PackageManifest::runsOn(std::string_view platform) const {
    return platforms.empty() || std::find(platforms.begin(), platforms.end(), platform) != platforms.end();
}

bool PackageManifest::load(const fs::path& folder, PackageManifest& out, std::string* error) {
    const fs::path file = folder / "package.json";
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot read " + file.string();
        return false;
    }
    json j = json::parse(in, nullptr, false, true);
    if (j.is_discarded()) {
        if (error) *error = file.string() + ": invalid JSON";
        return false;
    }
    out.folder = folder;
    std::string err;
    if (!fromJson(j, out, &err)) {
        if (error) *error = file.string() + ": " + err;
        return false;
    }
    return true;
}

const char* PackageManifest::contextNames() const {
    switch (contexts & 7u) {
        case kContextServer: return "server";
        case kContextClient: return "client";
        case kContextEditor: return "editor";
        case kContextServer | kContextClient: return "server, client";
        case kContextServer | kContextEditor: return "server, editor";
        case kContextClient | kContextEditor: return "client, editor";
        case 7u: return "server, client, editor";
        default: return "-";
    }
}

// ============================================================================ native libraries

namespace native {

namespace {
std::vector<PackageEntryFunction>& staticEntries() {
    static std::vector<PackageEntryFunction> entries;
    return entries;
}
}  // namespace

void registerStatic(PackageEntryFunction entry) {
    if (entry) staticEntries().push_back(entry);
}

const PackageEntry* staticEntry(std::string_view id) {
    for (PackageEntryFunction fn : staticEntries())
        if (const PackageEntry* e = fn(); e && e->id && id == e->id) return e;
    return nullptr;
}

const char* platformFamily() {
#if defined(_WIN32)
    return "windows";
#elif defined(__EMSCRIPTEN__)
    return "web";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

bool staticPackages() {
#ifdef __EMSCRIPTEN__
    return true;
#else
    return false;
#endif
}

std::string libraryFileName(std::string_view base) {
#if defined(_WIN32)
    return std::string(base) + ".dll";
#elif defined(__EMSCRIPTEN__)
    return std::string(base) + " (linked into the module)";
#elif defined(__APPLE__)
    return "lib" + std::string(base) + ".dylib";
#else
    return "lib" + std::string(base) + ".so";
#endif
}

const char* platformName() {
#if defined(_WIN32)
    return "windows-x64";
#elif defined(__EMSCRIPTEN__)
    return "web-wasm32";
#elif defined(__APPLE__)
    return "macos-arm64";
#elif defined(__aarch64__)
    return "linux-arm64";
#else
    return "linux-x64";
#endif
}

void* open(const fs::path& file, std::string* error) {
#if defined(_WIN32)
    // Dependencies of the library are searched next to it too (prebuilt packages bring theirs).
    // Only with a full path: Windows refuses that flag for a bare name ("d3d12.dll": the program's folder and System32).
    const DWORD beside = file.is_absolute() ? LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR : 0;
    HMODULE h = LoadLibraryExW(file.wstring().c_str(), nullptr, beside | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!h && error) {
        char buffer[512] = {};
        FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, GetLastError(), 0, buffer, sizeof(buffer), nullptr);
        *error = buffer;
        while (!error->empty() && (error->back() == '\n' || error->back() == '\r' || error->back() == ' ')) error->pop_back();
    }
    return h;
#elif defined(__EMSCRIPTEN__)
    if (error) *error = "the web build has no shared libraries (packages are linked into the module)";
    (void)file;
    return nullptr;
#else
    void* h = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h && error) *error = dlerror();
    return h;
#endif
}

void* symbol(void* library, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#elif defined(__EMSCRIPTEN__)
    (void)library;
    (void)name;
    return nullptr;
#else
    return dlsym(library, name);
#endif
}

fs::path executableDirectory() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return fs::path(std::wstring(buffer, n)).parent_path();
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) != 0) return fs::current_path();
    return fs::weakly_canonical(buffer).parent_path();
#elif defined(__EMSCRIPTEN__)
    return fs::current_path();  // the module's file system: the folder the page put the game in
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::current_path() : p.parent_path();
#endif
}

}  // namespace native

// ============================================================================ PackageCatalog

PackageCatalog& PackageCatalog::instance() {
    static PackageCatalog catalog;
    return catalog;
}

void PackageCatalog::addFound(PackageManifest m, const fs::path& binaryDir) {
    for (size_t i = 0; i < packages_.size(); ++i) {
        if (packages_[i].id != m.id) continue;
        if (packages_[i].source == m.source) {
            scanErrors_.push_back("package " + m.id + " found twice: " + packages_[i].folder.string() + " and " + m.folder.string());
            return;
        }
        // A project package with the id of an engine package overrides it (a patched copy).
        if (m.source == PackageSource::Project) {
            packages_[i] = std::move(m);
            binaryDirs_[i] = binaryDir;
        }
        return;
    }
    packages_.push_back(std::move(m));
    binaryDirs_.push_back(binaryDir);
}

void PackageCatalog::scanEngine(const fs::path& packagesDir, const fs::path& binaryDir) {
    std::error_code ec;
    std::vector<fs::path> folders;
    for (const auto& entry : fs::directory_iterator(packagesDir, ec))
        if (entry.is_directory() && fs::exists(entry.path() / "package.json")) folders.push_back(entry.path());
    std::sort(folders.begin(), folders.end());
    for (const fs::path& folder : folders) {
        PackageManifest m;
        m.source = PackageSource::Engine;
        std::string error;
        if (!PackageManifest::load(folder, m, &error)) {
            scanErrors_.push_back(error);
            continue;
        }
        addFound(std::move(m), binaryDir);
    }
}

void PackageCatalog::scanProject(const fs::path& projectDir) {
    signatures_.clear();
    // Forget the previous project's packages (an overridden engine package comes back on the
    // next scanEngine; libraries already loaded stay loaded).
    for (size_t i = packages_.size(); i-- > 0;)
        if (packages_[i].source == PackageSource::Project) {
            packages_.erase(packages_.begin() + static_cast<std::ptrdiff_t>(i));
            binaryDirs_.erase(binaryDirs_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    std::error_code ec;
    std::vector<fs::path> folders;
    for (const auto& entry : fs::directory_iterator(projectDir / "Packages", ec))
        if (entry.is_directory() && fs::exists(entry.path() / "package.json")) folders.push_back(entry.path());
    std::sort(folders.begin(), folders.end());
    for (const fs::path& folder : folders) {
        PackageManifest m;
        m.source = PackageSource::Project;
        std::string error;
        if (!PackageManifest::load(folder, m, &error)) {
            scanErrors_.push_back(error);
            continue;
        }
        // Built by the editor from Packages/<id>/Native: Library/PackageBuilds/<id>
        addFound(std::move(m), projectDir / "Library" / "PackageBuilds" / folder.filename());
    }
}

void PackageCatalog::add(PackageManifest manifest, const fs::path& binaryDir) {
    manifest.source = PackageSource::Build;
    addFound(std::move(manifest), binaryDir);
}

const PackageManifest* PackageCatalog::find(std::string_view id) const {
    for (const PackageManifest& m : packages_)
        if (m.id == id) return &m;
    return nullptr;
}

fs::path PackageCatalog::findLibrary(const PackageManifest& m, const std::string& base) const {
    const std::string file = native::libraryFileName(base);
    std::vector<fs::path> candidates;
    for (size_t i = 0; i < packages_.size(); ++i)
        if (&packages_[i] == &m || packages_[i].id == m.id) {
            candidates.push_back(binaryDirs_[i] / file);
            break;
        }
    if (!m.folder.empty()) candidates.push_back(m.folder / "Plugins" / native::platformName() / file);  // prebuilt
    std::error_code ec;
    for (const fs::path& p : candidates)
        if (fs::exists(p, ec)) return p;
    return candidates.empty() ? fs::path(file) : candidates.front();
}

void PackageCatalog::setTrust(PackageTrust trust) {
    trust_ = std::move(trust);
    signatures_.clear();
}

void PackageCatalog::setRevokedKeys(RevokedPackageKeys keys) {
    revokedKeys_ = std::move(keys);
    signatures_.clear();
}

const PackageSignatureCheck& PackageCatalog::signature(const PackageManifest& m) {
    static const PackageSignatureCheck none;
    if (m.source != PackageSource::Project || m.folder.empty()) return none;
    auto it = signatures_.find(m.id);
    if (it == signatures_.end()) {
        auto key = trust_.keys.find(m.id);
        it = signatures_.emplace(m.id, verifyPackageSignature(m.folder, key == trust_.keys.end() ? std::string_view() : key->second, revokedKeys_)).first;
    }
    return it->second;
}

std::string PackageCatalog::untrusted(const PackageManifest& m) {
    if (m.source != PackageSource::Project) return {};
    const PackageSignatureCheck& check = signature(m);
    switch (check.status) {
        case PackageSignatureStatus::Valid: break;
        case PackageSignatureStatus::Invalid: return "not loaded, the package's signature is invalid: " + check.error;
        case PackageSignatureStatus::Revoked: return "not loaded, the package's signing key is not trusted any more: " + check.error;
        case PackageSignatureStatus::Unsigned:
            if (trust_.keys.count(m.id)) return "not loaded: the package is not signed, but it was installed signed (" + trust_.keys.at(m.id) + ")";
            if (trust_.requireSigned) return "not loaded: the project allows only signed packages (Project Settings > Packages)";
            break;
    }
    return {};
}

void* PackageCatalog::loadLibrary(const PackageManifest& m, const std::string& base, std::string* error) {
    // also for a library that is in the process already: a key may be revoked while the editor runs
    if (std::string why = untrusted(m); !why.empty()) {
        if (signature(m).status == PackageSignatureStatus::Revoked)
            for (auto& [name, lib] : libraries_)
                if (name == base) lib.distrusted = true;
        if (error) *error = std::move(why);
        return nullptr;
    }
    for (auto& [name, lib] : libraries_) {
        if (name != base) continue;
        if (!lib.distrusted) return lib.handle;
        // the package was updated to trusted files, but this process still has the library made from the old ones
        if (error) *error = "not loaded: a library signed with a revoked key is still in memory under this name: restart the editor";
        return nullptr;
    }
    const fs::path file = findLibrary(m, base);
    std::error_code ec;
    if (!fs::exists(file, ec)) {
        if (error) *error = "library not found: " + file.string() + (m.source == PackageSource::Project ? " (build the package: Package Manager > Build)" : "");
        return nullptr;
    }
    std::string why;
    void* handle = native::open(file, &why);
    if (!handle) {
        if (error) *error = "cannot load " + file.string() + ": " + why;
        return nullptr;
    }
    Library lib;
    const std::u8string path = file.u8string();  // string() throws on Windows when a folder's name is not in the system's code page
    lib.file.assign(path.begin(), path.end());
    lib.handle = handle;
    libraries_.emplace_back(base, lib);
    return handle;
}

const PackageEntry* PackageCatalog::loadRuntime(const PackageManifest& m, std::string* error) {
    if (!m.nativeRuntime) return nullptr;
    const std::string base = m.runtimeLibrary();
    if (const PackageEntry* linked = native::staticEntry(m.id)) return linked;  // linked into the executable
    if (native::staticPackages()) {
        if (error) *error = "package " + m.id + " is not part of this build (not linked into the module)";
        return nullptr;
    }
    void* handle = loadLibrary(m, base, error);
    if (!handle) return nullptr;
    for (auto& [name, lib] : libraries_)
        if (name == base && lib.entry) return lib.entry;
    auto fn = reinterpret_cast<PackageEntryFunction>(native::symbol(handle, "mePackageEntry"));
    const PackageEntry* entry = fn ? fn() : nullptr;
    if (!entry) {
        if (error) *error = native::libraryFileName(base) + " is not a package library (no mePackageEntry)";
        return nullptr;
    }
    if (entry->abiVersion != kPackageAbiVersion) {
        if (error)
            *error = native::libraryFileName(base) + " was built for engine " + (entry->engineVersion ? entry->engineVersion : "?") +
                     " (package ABI " + std::to_string(entry->abiVersion) + ", this engine " + kEngineVersion + " needs ABI " +
                     std::to_string(kPackageAbiVersion) + "): rebuild it against this engine's SDK";
        return nullptr;
    }
    if (!entry->id || m.id != entry->id) {
        if (error) *error = native::libraryFileName(base) + " belongs to package " + (entry->id ? entry->id : "?") + ", not " + m.id;
        return nullptr;
    }
    for (auto& [name, lib] : libraries_)
        if (name == base) lib.entry = entry;
    return entry;
}

void* PackageCatalog::loadEditorLibrary(const PackageManifest& m, std::string* error) {
    if (!m.nativeEditor) return nullptr;
    return loadLibrary(m, m.editorLibrary(), error);
}

bool PackageCatalog::isLoaded(const PackageManifest& m) const {
    for (const auto& [name, lib] : libraries_)
        if (name == m.runtimeLibrary() || name == m.editorLibrary()) return true;
    return false;
}

// ============================================================================ resolution

std::vector<std::string> resolveEnabledPackages(const PackageCatalog& catalog, const ProjectSettings& settings,
                                                std::vector<std::string>* warnings) {
    std::vector<std::string> order;
    std::unordered_set<std::string> done, visiting;
    const Version engine = [] {
        Version v;
        Version::parse(kEngineVersion, v);
        return v;
    }();

    std::function<void(const std::string&, const std::string&)> visit = [&](const std::string& id, const std::string& neededBy) {
        if (done.count(id)) return;
        const PackageManifest* m = catalog.find(id);
        if (!m) {
            if (warnings) {
                if (neededBy.empty()) warnings->push_back("package " + id + " is enabled in the project but not installed");
                else warnings->push_back("package " + neededBy + " needs " + id + ", which is not installed");
            }
            return;
        }
        if (!visiting.insert(id).second) {
            if (warnings) warnings->push_back("packages depend on each other in a cycle: " + id);
            return;
        }
        if (!m->engine.empty()) {
            Version needed;
            if (Version::parse(m->engine, needed) && engine < needed && warnings)
                warnings->push_back("package " + id + " needs engine " + m->engine + " or newer (this is " + kEngineVersion + ")");
        }
        for (const PackageDependency& dep : m->dependencies) {
            const PackageManifest* d = catalog.find(dep.id);
            if (dep.optional) {
                // Used when present and enabled; never switched on by this package.
                continue;
            }
            if (d && !versionMatches(d->version, dep.version) && warnings)
                warnings->push_back("package " + id + " needs " + dep.id + " " + dep.version + ", installed is " + d->version);
            auto off = settings.packages.enabled.find(dep.id);
            if (off != settings.packages.enabled.end() && !off->second && warnings)
                warnings->push_back("package " + id + " needs " + dep.id + ": it stays enabled");
            visit(dep.id, id);
        }
        visiting.erase(id);
        done.insert(id);
        order.push_back(id);
    };

    // A package that is only on by default does not bring back one the project switched off: it goes with it.
    const auto needsOff = [&](const auto& self, const PackageManifest& m, size_t depth) -> bool {
        return depth <= catalog.packages().size() && std::any_of(m.dependencies.begin(), m.dependencies.end(), [&](const PackageDependency& dep) {
            const PackageManifest* d = dep.optional ? nullptr : catalog.find(dep.id);
            if (!d || d->required) return false;
            const auto it = settings.packages.enabled.find(dep.id);
            return it != settings.packages.enabled.end() ? !it->second : self(self, *d, depth + 1);
        });
    };
    // Optional dependencies only order packages (a package comes after the ones it can use).
    std::vector<const PackageManifest*> wanted;
    for (const PackageManifest& m : catalog.packages()) {
        auto it = settings.packages.enabled.find(m.id);
        const bool on = m.required || (it != settings.packages.enabled.end() ? it->second : m.enabledByDefault && !needsOff(needsOff, m, 0));
        if (on) wanted.push_back(&m);
    }
    auto isWanted = [&](const std::string& id) {
        return std::any_of(wanted.begin(), wanted.end(), [&](const PackageManifest* w) { return w->id == id; });
    };
    // Two packages may each use the other when it is there (a renderer that draws a package's effects, whose
    // drawing code uses the renderer): the one reached second does not wait for the first.
    std::unordered_set<std::string> ordering;
    std::function<void(const PackageManifest*)> visitWithOptional = [&](const PackageManifest* m) {
        if (done.count(m->id) || visiting.count(m->id) || !ordering.insert(m->id).second) return;
        for (const PackageDependency& dep : m->dependencies)
            if (dep.optional && isWanted(dep.id))
                if (const PackageManifest* d = catalog.find(dep.id)) visitWithOptional(d);
        visit(m->id, "");
    };
    for (const PackageManifest* m : wanted) visitWithOptional(m);
    for (const auto& [id, on] : settings.packages.enabled)
        if (on && !catalog.find(id)) visit(id, "");  // reports the missing package
    return order;
}

// ============================================================================ PackageSet

PackageSet::PackageSet() = default;
PackageSet::~PackageSet() { clear(); }

void PackageSet::clear() {
    // Last created goes first (a package may use one it depends on until it is gone).
    while (!active_.empty()) active_.pop_back();
    enabled_.clear();
}

void PackageSet::load(const ProjectSettings& settings, uint32_t context, std::vector<std::string>* warnings) {
    clear();
    PackageCatalog& catalog = PackageCatalog::instance();
    PackageTrust trust;
    trust.requireSigned = settings.packages.requireSigned;
    for (const PackageRef& ref : settings.packages.installed)
        if (!ref.publicKey.empty()) trust.keys[ref.id] = ref.publicKey;
    if (trust.requireSigned != catalog.trust().requireSigned || trust.keys != catalog.trust().keys) catalog.setTrust(std::move(trust));
    if (warnings)
        for (const std::string& e : catalog.scanErrors()) warnings->push_back(e);
    enabled_ = resolveEnabledPackages(catalog, settings, warnings);
    for (const std::string& id : enabled_) {
        const PackageManifest* m = catalog.find(id);
        if (!m || !(m->contexts & context) || !m->nativeRuntime) continue;
        if (!m->runsOn(native::platformFamily())) continue;  // e.g. the UDP transport in a browser: another one takes its place
        std::string error;
        const PackageEntry* entry = catalog.loadRuntime(*m, &error);
        if (!entry) {
            if (warnings) warnings->push_back("package " + id + ": " + error);
            continue;
        }
        if (!entry->create) continue;  // a library only
        std::unique_ptr<Package> p = entry->create();
        if (!p) continue;
        Active a;
        a.id = id;
        a.manifest = std::make_unique<PackageManifest>(*m);  // the catalog may be rescanned while this lives
        p->manifest_ = a.manifest.get();
        p->configure(settings);
        a.package = std::move(p);
        active_.push_back(std::move(a));
    }
}

bool PackageSet::enabled(std::string_view id) const {
    return std::find(enabled_.begin(), enabled_.end(), id) != enabled_.end();
}

void PackageSet::configure(const ProjectSettings& settings) {
    for (auto& a : active_) a.package->configure(settings);
}

void PackageSet::registerComponents(ComponentRegistry& registry) const {
    for (const auto& a : active_) a.package->registerComponents(registry);
}

Package* PackageSet::find(std::string_view id) const {
    for (const auto& a : active_)
        if (a.id == id) return a.package.get();
    return nullptr;
}

}  // namespace me

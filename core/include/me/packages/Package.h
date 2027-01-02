#pragma once
// Packages: everything beyond the core is a package. The core only
// knows worlds, components, events, assets, projects and how to find, load and switch packages
// on and off; networking, physics, rendering, scripting, the editor's tools... are packages.
//
// A package is a folder with a package.json:
//
//   me.physics/
//     package.json        id, version, dependencies (with version ranges), where it runs,
//                         which native libraries and C# assemblies it has, samples
//     CMakeLists.txt      builds the native libraries: me_add_package(...) (cmake/Packages.cmake)
//     include/ src/       runtime library (C++): server, client and the editor's play mode
//     editor/             editor library (C++): windows, inspector tools, importers
//     Documentation~/     the package's manual (pl/, en/): overview, quick start
//     Samples~/           examples a project can import (Package Manager > Samples)
//     locales/            translations of the package's editor texts
//     tests/
//
// Native libraries are shared libraries (me.physics.dll / libme.physics.so) loaded at run time,
// so a package can be added to a compiled engine without its source code or rebuilding the
// editor: it is built against the engine's SDK (find_package(MultiEngine)), or the editor
// builds it from a project's Packages/<id>/Native folder. Where packages come from:
//   - engine packages:  <engine>/packages/<id>/, libraries next to the executables
//   - project packages: <project>/Packages/<id>/, libraries in Library/PackageBuilds/<id>/
//                       (built by the editor) or Plugins/<platform>/ (prebuilt)
//   - a game build:     game.json lists the packages, libraries next to the executable
//
// A package's runtime library exposes one object derived from Package (below); its editor
// library one derived from me::editor::EditorPackage (editor/include/me/editor/EditorPackage.h).
// Packages extend each other through interfaces: a package that wants to hear about network
// worlds also derives from me::NetcodeHooks (package me.netcode), and me.netcode finds it with
// PackageSet::each<NetcodeHooks>(). A package's own API is simply its public headers.
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Export.h"
#include "me/core/Version.h"
#include "me/packages/PackageSigning.h"
#include "me/packages/VendorFiles.h"

namespace me {

class ComponentRegistry;
struct ProjectSettings;

// Where a package has code (package.json "contexts": ["server", "client", "editor"]).
enum PackageContext : uint32_t {
    kContextServer = 1u << 0,
    kContextClient = 1u << 1,
    kContextEditor = 1u << 2,
};

enum class PackageSource : uint8_t {
    Engine,   // ships with the engine (<engine>/packages)
    Project,  // installed into the project (<project>/Packages)
    Build,    // listed by a game build (game.json)
};

struct PackageDependency {
    std::string id;
    std::string version;    // range, see versionMatches() ("^0.4.0", ">=1.0.0", "*", ...)
    bool optional = false;  // used when present, not switched on by this package
    // "editorDependencies": only the package's editor library uses it (its runtime library does not link it
    // and works without it). Like an optional one for everything but the editor library's build.
    bool editorOnly = false;
};

struct PackageSample {
    std::string name;
    std::string description;
    std::string path;       // relative to the package folder, e.g. "Samples~/Basics"
    std::vector<std::string> packages;  // what it uses besides its package and what that depends on: importing it switches them on
};

struct PackageManifest {
    std::string id;           // "me.physics": stable, used in project settings and dependencies
    std::string displayName;  // "Physics (Jolt)"
    std::string version = "0.0.0";
    std::string engine;       // oldest engine version the package works with ("" = any)
    std::string description;
    std::string category;     // "Rendering", "Networking", "Simulation", "Tools", ...
    std::string author;
    std::string license;      // SPDX identifier, e.g. "MIT" ("" = not stated)
    std::string url;          // documentation / source repository
    std::vector<PackageDependency> dependencies;
    uint32_t contexts = 0;    // PackageContext bits
    bool required = false;    // always on: the engine does not work without it
    bool enabledByDefault = true;
    bool nativeRuntime = false;  // "native": ["runtime", "editor"]
    bool nativeEditor = false;
    std::vector<std::string> managed;  // C# assemblies the package adds ("MultiEngine.Physics")
    // Third-party shared libraries its runtime library needs at run time (base names, next to the
    // engine's executables: "SDL3" -> SDL3.dll / libSDL3.so*); game builds copy them.
    std::vector<std::string> libraries;
    std::vector<PackageSample> samples;
    // Libraries of a vendor the package uses and the engine does not ship ("vendorFiles", see VendorFiles.h).
    VendorFiles vendorFiles;
    // Where the package runs ("platforms": windows, linux, macos, web); empty: everywhere. A package that does not run
    // on this platform is left out of the build and its runtime part is not started (PackageSet::load).
    std::vector<std::string> platforms;
    bool runsOn(std::string_view platform) const;

    // Filled when the package is found.
    std::filesystem::path folder;  // the package folder (package.json, docs, samples); empty in game builds
    PackageSource source = PackageSource::Engine;

    static bool fromJson(const nlohmann::json& j, PackageManifest& out, std::string* error = nullptr);
    nlohmann::json toJson() const;
    // Reads <folder>/package.json.
    static bool load(const std::filesystem::path& folder, PackageManifest& out, std::string* error = nullptr);

    // Library base names: "me.physics" -> me.physics.dll / libme.physics.so
    std::string runtimeLibrary() const { return id; }
    std::string editorLibrary() const { return id + ".editor"; }
    const char* contextNames() const;  // "server, client, editor"
};

// The runtime part of a package: one per enabled package and process (the editor, a game
// server, a game client). Created when the project's packages are loaded, destroyed (in
// reverse order) when they change or the project closes.
class Package {
public:
    virtual ~Package() = default;
    // Project settings at start and whenever they change (editor).
    virtual void configure(const ProjectSettings& /*settings*/) {}
    // Components the package adds (before the game's C# types).
    virtual void registerComponents(ComponentRegistry& /*registry*/) {}

    const PackageManifest& manifest() const { return *manifest_; }

private:
    friend class PackageSet;
    const PackageManifest* manifest_ = nullptr;
};

// For a package with something to do before the game client makes its window and graphics device, like a platform whose
// overlay draws over the game (package me.steam). Its runtime object derives from this too; the client finds it with
// PackageSet::each, after the settings were given. Not called in the editor and on a dedicated server.
class IBeforeGraphics {
public:
    virtual ~IBeforeGraphics() = default;
    // False: the game should end now, without a window (the platform starts it again itself).
    virtual bool beforeGraphics() = 0;
};

using PackageFactory = std::unique_ptr<Package> (*)();

// What a package's runtime library exports as `mePackageEntry` (generated by me_add_package).
struct PackageEntry {
    uint32_t abiVersion;        // kPackageAbiVersion of the SDK it was built with
    const char* id;
    const char* engineVersion;  // kEngineVersion of the SDK it was built with
    PackageFactory create;      // nullptr: a library only (an API for other packages)
};
using PackageEntryFunction = const PackageEntry* (*)();

// Shared libraries, loaded once and kept for the whole process (code and objects of a package
// may be referenced until exit, so they are never unloaded).
namespace native {
// Packages linked into the executable (the web build, docs/design/web-builds.md: a browser loads one WebAssembly
// module, there are no shared libraries). Each one registers its entry before main(); PackageCatalog::loadRuntime
// takes a registered entry instead of opening a library. Generated by me_add_package / me_link_packages
// (cmake/Packages.cmake), nothing to call by hand.
void registerStatic(PackageEntryFunction entry);
// The entry registered for a package id, or nullptr.
const PackageEntry* staticEntry(std::string_view id);
// True when this build links its packages statically (no package libraries on disk).
bool staticPackages();
// "me.physics" -> "me.physics.dll" (Windows) / "libme.physics.so" (Linux) / "libme.physics.dylib"
std::string libraryFileName(std::string_view base);
// "windows-x64", "linux-x64", "linux-arm64", "macos-arm64": the Plugins/<platform> folder of prebuilt packages
const char* platformName();
// The platform's family, as package.json "platforms" names it: "windows", "linux", "macos" or "web".
const char* platformFamily();
void* open(const std::filesystem::path& file, std::string* error);
// Folder of the running executable (where the engine's libraries are).
std::filesystem::path executableDirectory();
void* symbol(void* library, const char* name);
}  // namespace native

// Which project packages may load native code (ProjectSettings::packages, see PackageSigning.h).
struct PackageTrust {
    bool requireSigned = false;                // unsigned project packages load no native libraries
    std::map<std::string, std::string> keys;   // package id -> the only key it may be signed with
};

// Every package this process knows about (found on disk or listed by a game build), and the
// native libraries loaded from them.
class PackageCatalog {
public:
    static PackageCatalog& instance();

    // Engine packages: every <packagesDir>/*/package.json; their libraries are in binaryDir.
    void scanEngine(const std::filesystem::path& packagesDir, const std::filesystem::path& binaryDir);
    // Project packages: <projectDir>/Packages/*/package.json (replaces the previous project's).
    void scanProject(const std::filesystem::path& projectDir);
    // A package listed by a game build; its libraries are in binaryDir.
    void add(PackageManifest manifest, const std::filesystem::path& binaryDir);

    const std::vector<PackageManifest>& packages() const { return packages_; }
    const PackageManifest* find(std::string_view id) const;
    // Problems found while scanning (unreadable package.json, duplicate ids, ...).
    const std::vector<std::string>& scanErrors() const { return scanErrors_; }

    // Where a native library of this package is looked for (first existing wins).
    std::filesystem::path findLibrary(const PackageManifest& m, const std::string& base) const;
    // Loads the runtime library of a package (once). nullptr when it has none or it failed
    // (`error` says why: missing file, built for another engine, ...).
    const PackageEntry* loadRuntime(const PackageManifest& m, std::string* error);
    // Loads the editor library of a package (once) and returns its handle (nullptr on error);
    // the editor reads its entry point.
    void* loadEditorLibrary(const PackageManifest& m, std::string* error);
    // True if a library of this package is already loaded in this process: a changed binary
    // takes effect only after a restart.
    bool isLoaded(const PackageManifest& m) const;

    // Signatures of project packages are checked before their native libraries load: an invalid
    // signature always stops them, a missing one when the trust says so.
    void setTrust(PackageTrust trust);
    const PackageTrust& trust() const { return trust_; }
    // Signing keys the project's registry revoked: a project package signed with one never loads its native libraries.
    // Set before PackageSet::load; it stays until the next call.
    void setRevokedKeys(RevokedPackageKeys keys);
    const RevokedPackageKeys& revokedKeys() const { return revokedKeys_; }
    // The signature check of a project package (cached until the next scanProject, setTrust or setRevokedKeys;
    // Unsigned for engine packages and game builds).
    const PackageSignatureCheck& signature(const PackageManifest& m);
    // Forgets cached signature checks (after a package's files changed).
    void forgetSignatures() { signatures_.clear(); }

private:
    struct Library {
        std::string file;  // full path
        void* handle = nullptr;
        const PackageEntry* entry = nullptr;
        bool distrusted = false;  // its key was revoked while it was loaded: never used again in this process
    };
    void addFound(PackageManifest m, const std::filesystem::path& binaryDir);
    void* loadLibrary(const PackageManifest& m, const std::string& base, std::string* error);
    std::string untrusted(const PackageManifest& m);  // why its native libraries may not load (empty: they may)

    std::vector<PackageManifest> packages_;
    std::vector<std::filesystem::path> binaryDirs_;  // per package (parallel to packages_)
    std::vector<std::string> scanErrors_;
    std::vector<std::pair<std::string, Library>> libraries_;  // by library base name
    PackageTrust trust_;
    std::map<std::string, PackageSignatureCheck> signatures_;  // by package id
    RevokedPackageKeys revokedKeys_;
};

// Which packages a project uses: required ones, the ones it switched on, the ones on by default
// that it did not switch off (nor anything they need), project packages, plus everything those depend on (in
// dependency order). Version ranges of dependencies are checked; problems go to `warnings`.
std::vector<std::string> resolveEnabledPackages(const PackageCatalog& catalog, const ProjectSettings& settings,
                                                std::vector<std::string>* warnings = nullptr);

// The packages of one project that are active in this process, with their runtime objects.
class PackageSet {
public:
    PackageSet();
    ~PackageSet();
    PackageSet(const PackageSet&) = delete;
    PackageSet& operator=(const PackageSet&) = delete;

    // (Re)creates the runtime objects of the enabled packages that run in `context`
    // (kContextServer / kContextClient bits; the editor passes both). Loads their libraries.
    void load(const ProjectSettings& settings, uint32_t context, std::vector<std::string>* warnings = nullptr);
    void clear();

    bool enabled(std::string_view id) const;
    const std::vector<std::string>& enabledIds() const { return enabled_; }

    void configure(const ProjectSettings& settings);
    void registerComponents(ComponentRegistry& registry) const;

    // The runtime object of a package (nullptr if disabled, not in this context or it has none).
    Package* find(std::string_view id) const;

    // Every active package implementing an extension interface (in dependency order), e.g.
    //   packages.each<NetcodeHooks>([&](NetcodeHooks& h) { h.onServerCreated(server); });
    template <class T, class F>
    void each(F&& fn) const {
        for (const Active& a : active_)
            if (T* t = dynamic_cast<T*>(a.package.get())) fn(*t);
    }
    template <class T, class F>
    void eachReverse(F&& fn) const {
        for (auto it = active_.rbegin(); it != active_.rend(); ++it)
            if (T* t = dynamic_cast<T*>(it->package.get())) fn(*t);
    }

private:
    struct Active {
        std::string id;
        std::unique_ptr<PackageManifest> manifest;
        std::unique_ptr<Package> package;  // destroyed before its manifest
    };
    std::vector<std::string> enabled_;  // in dependency order
    std::vector<Active> active_;
};

}  // namespace me

// Implemented by a package's runtime library: returns its Package object. Name it in
// me_add_package(RUNTIME_FACTORY <name>); the generated entry point calls it.
//   std::unique_ptr<me::Package> createPhysicsPackage() { return std::make_unique<PhysicsPackage>(); }

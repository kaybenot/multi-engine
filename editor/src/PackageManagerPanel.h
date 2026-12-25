#pragma once
// The Package Manager window (PackageManager.cpp): the project's packages, installing them from git, a folder or the
// registry, their samples, and the signing keys the registry revoked (docs/design/package-registry.md). Loading packages
// into the editor is EditorApp's (EditorPackages.cpp).
#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "PanelContext.h"
#include "VendorInstall.h"
#include "me/packages/PackageRegistry.h"

namespace me {
struct PackageManifest;
struct PackageSample;
}  // namespace me

namespace me::editor {

class GitClient;

class PackageManagerPanel final : public Panel {
public:
    PackageManagerPanel(PanelContext& context, GitClient& git) : Panel(context), git_(git) {}
    struct Host {
        std::function<void()> askUrl;     // the dialog "Package from git URL"; the answer: addFromGit()
        std::function<void()> askFolder;  // the system's folder dialog; the answer: addFromFolder()
        std::function<void(const std::string& id, bool enabled)> setEnabled;
        std::function<void(std::function<void()> then)> closeWindows;  // asks about unsaved changes in windows, then goes on
        std::function<void()> reload;       // the project's packages are loaded again now
        std::function<void()> reloadLater;  // ... at the start of the next frame
        std::function<void()> reloadAndBuildLater;  // ... and then the scripts are built
        std::function<void(const std::string& page)> openDocumentation;
        std::function<void(const std::filesystem::path& folder)> showFolder;  // in the Project window
        // C++ of project packages (PackageBuild.cpp)
        std::function<bool(const PackageManifest& m)> hasNativeSource;
        std::function<bool(const PackageManifest& m)> outdated;
        std::function<void(const std::vector<std::string>& ids)> build;
        std::function<void()> buildOutdated;
        std::function<void(const std::string& folder)> clearBuild;  // forgets what was compiled from Packages/<folder>
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;
    void wait();  // for the downloads running now (the editor quits)

    void addFromGit(const std::string& url);  // "https://host/user/name.git#v1"
    void addFromFolder(const std::filesystem::path& folder);
    void importSample(const PackageManifest& m, const PackageSample& sample);

    // ---- the registry
    // Loads the project's registry when it is not there yet. False: loading; whenRegistryLoaded() says when it is done.
    bool registryReady();
    void whenRegistryLoaded(std::function<void()> fn) { indexWaiters_.push_back(std::move(fn)); }  // on the main thread
    struct RegistryAnswer {
        PackageRegistryIndex index;
        std::string url;    // where it was loaded from
        std::string error;  // why it could not be read
    };
    RegistryAnswer registry();
    // Downloads a version's archive from the package's Releases, checks its SHA-256 and signature (in the background),
    // then installs it into Packages/<id> (replacing an older version). False when it cannot start (`error` says why).
    bool installFromRegistry(const std::string& id, const std::string& version, std::string* error = nullptr);
    void updateInstall();  // every frame: finishes a download on the main thread
    bool loadingRegistry() const { return indexState_ == 1; }
    bool installing() const { return install_.state != 0; }
    const std::string& installingId() const { return install_.id; }
    void whenInstalled(std::function<void(bool ok, const std::string& status)> fn) { install_.waiters.push_back(std::move(fn)); }

    // Signing keys the registry revoked: a copy in the user's folder (revoked-keys.json, by registry) is used from the
    // moment a project opens, and is refreshed in the background when the project has signed packages.
    void useRevokedKeys();     // the copy for this project's registry -> PackageCatalog
    void checkRevokedKeys();   // asks for the registry's current list (the answer: updateRevokedKeys)
    void updateRevokedKeys();  // every frame: takes over a list that was just loaded
    // Project packages signed with a revoked key that load no native library anyway.
    std::vector<std::string> revokedPackageWarnings() const;

private:
    void drawRegistryDetails(const std::string& id);
    void drawVendorFiles(const PackageManifest& m);  // a graphics card vendor's libraries: license, download, state
    void remove(const std::string& id);
    void update(const std::string& id);
    void packagesChanged();  // after installing, removing or updating some
    std::string registryUrl() const;  // the project's, or the engine's public registry
    void fetchRegistry();

    GitClient& git_;
    Host host_;
    std::string selected_;       // "pkg:<id>", "missing:<id>", "reg:<id>"
    std::string versionChoice_;  // the version picked in the details of a registry package
    // the registry's index, loaded on a thread
    PackageRegistryIndex index_;
    std::string indexStatus_;
    std::string loadedFrom_;          // URL of index_
    std::atomic<int> indexState_{0};  // 0 idle, 1 loading, 2 done
    std::thread indexThread_;
    std::mutex mutex_;
    std::vector<std::function<void()>> indexWaiters_;  // whenRegistryLoaded
    struct Install {
        std::thread thread;
        std::atomic<int> state{0};  // 0 idle, 1 downloading and checking, 2 done (main thread finishes it)
        std::string id, version, publicKey, status;
        bool ok = false;
        std::filesystem::path work, folder;  // Library/PackageDownloads/<id>-<version>, the checked package folder in it
        std::vector<std::function<void(bool ok, const std::string& status)>> waiters;  // whenInstalled
    } install_;
    VendorInstall vendor_;
    std::string vendorAccepted_;   // "<package id> <version>": its license was ticked
    std::string vendorStatus_;     // how the last download ended, for vendorStatusId_
    std::string vendorStatusId_;
    bool vendorOk_ = false;
    bool revokedKeysWanted_ = false;              // checkRevokedKeys waits for a load that is running
    std::atomic<bool> revokedKeysLoaded_{false};  // index_ is new: updateRevokedKeys looks at its list
};

}  // namespace me::editor

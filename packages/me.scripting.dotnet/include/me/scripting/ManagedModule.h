#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/runtime/GameModule.h"
#include "me/packages/Package.h"
#include "me/scripting/NativeApi.h"

namespace me {

struct ProjectSettings;

// IGameModule implemented in C#. Loads Engine.Managed.dll (and through it every Game.*.dll
// in the same directory) and forwards all server/client callbacks to managed systems.
//
// The .NET runtime lives for the whole process; play sessions can be started and stopped
// any number of times. Gameplay code can be hot-reloaded with reload() between or during
// sessions as long as component/RPC definitions did not change.
class ManagedModule final : public IGameModule {
public:
    // engineManagedDir: Engine.Managed.dll (+ runtimeconfig); gameDir: the project's Game.*.dll.
    // Calling it again later (e.g. another project) re-initializes the C# side for that directory.
    // packageAssemblies: C# assemblies of the enabled packages (packageAssemblies()), loaded
    // with Engine.Managed before the game's code.
    static std::unique_ptr<ManagedModule> load(const std::filesystem::path& engineManagedDir, const std::filesystem::path& gameDir,
                                               std::string* error, const std::vector<std::filesystem::path>& packageAssemblies = {});
    // The C# assemblies of the enabled packages (package.json "managed"): engine packages' next to
    // Engine.Managed, prebuilt ones of project packages in Packages/<id>/Plugins/Managed.
    // context: only packages that run there (kContextServer / kContextClient bits).
    static std::vector<std::filesystem::path> packageAssemblies(const PackageSet& packages, const std::filesystem::path& engineManagedDir,
                                                                uint32_t context = kContextServer | kContextClient | kContextEditor);

    const char* name() const override { return "managed"; }
    bool registerTypes(ComponentRegistry& components, RpcRegistry& rpcs) override;
    std::unique_ptr<IServerListener> createServerListener(MapInstance& instance) override;
    std::unique_ptr<IProcessListener> createProcessListener(ServerHost& server) override;
    std::unique_ptr<IClientListener> createClientListener(ClientHost& client, int clientIndex) override;
    // Package me.auth (C#) verifies players and signs clients in; null without it.
    std::unique_ptr<IServerAuthenticator> createAuthenticator(ServerHost& server) override;
    std::unique_ptr<ICredentialSource> createCredentialSource(ClientHost& client, int clientIndex) override;

    // Re-load Game.*.dll from disk (e.g. after `dotnet build`). Returns false if it failed;
    // the previous code keeps running in that case. Component/message definitions may only
    // change when no world exists (edit mode): pass allowSchemaChange = true there.
    bool reload(bool allowSchemaChange = false);

    // Tells C# where it runs. role: "editor", "server" or "client"; folder: the project (editor)
    // or the game build's folder; args: command line options for C# ("db", "dbProvider",
    // "userData"). Call it after load() and again when the project settings change.
    void configure(const char* role, const std::filesystem::path& folder, const std::string& name, const ProjectSettings& settings,
                   const std::vector<std::string>& enabledModules, const nlohmann::json& args);

    // The editor's database browser: a JSON request, a JSON answer ({"ok": false, "error": ...}
    // on failure). Blocks while the database works, so call it from a worker thread.
    std::string packageRequest(const std::string& package, const std::string& json) const;
    std::string databaseRequest(const std::string& json) const { return packageRequest("me.database", json); }

    const abi::ManagedExports& exports() const { return exports_; }

    // The editor's function table for C# editor extensions (NativeApi::editorApi); set by the
    // editor before load(). Null in games and servers.
    static void setEditorApi(const void* api);

    ~ManagedModule() override;

private:
    ManagedModule() = default;
    static void samplePerformance(void* user);  // perf::Sampler: the C# heap and garbage collections
    abi::ManagedExports exports_{};
    double gcCount_ = -1, gcPauseMs_ = 0;
};

}  // namespace me

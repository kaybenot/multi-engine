#pragma once
#include <filesystem>
#include <memory>
#include <string>

#include "me/runtime/GameModule.h"
#include "me/scripting/NativeApi.h"

namespace me {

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
    static std::unique_ptr<ManagedModule> load(const std::filesystem::path& engineManagedDir,
                                               const std::filesystem::path& gameDir, std::string* error);

    const char* name() const override { return "managed"; }
    bool registerTypes(ComponentRegistry& components, RpcRegistry& rpcs) override;
    std::unique_ptr<IServerListener> createServerListener(ServerHost& server) override;
    std::unique_ptr<IClientListener> createClientListener(ClientHost& client, int clientIndex) override;

    // Re-load Game.*.dll from disk (e.g. after `dotnet build`). Returns false if it failed;
    // the previous code keeps running in that case. Component/message definitions may only
    // change when no world exists (edit mode): pass allowSchemaChange = true there.
    bool reload(bool allowSchemaChange = false);

    const abi::ManagedExports& exports() const { return exports_; }

private:
    ManagedModule() = default;
    abi::ManagedExports exports_{};
};

}  // namespace me

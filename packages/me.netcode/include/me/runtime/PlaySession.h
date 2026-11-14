#pragma once
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/net/LoopbackTransport.h"
#include "me/runtime/GameModule.h"

namespace me {
class PackageSet;
}

namespace me {

struct PlaySettings {
    int clientCount = 1;
    std::string sceneJson;  // scene loaded into the server world before systems start (may be empty);
                            // entity ids stored in it are kept (editor selection carries over).
                            // Its ClientOnly entities (cameras, ...) go to every client instead;
                            // Static ones are loaded by every client (and by the server if it needs them).
    NetConditions network;  // simulated lag / jitter / loss between server and clients
    ServerSettings server;
    ClientSettings client;
    uint64_t seed = 1;
};

// What the editor runs when you press Play: one server and N clients in the same process,
// each with its own World, talking through an in-memory network. Nothing is shared between
// them except the (immutable) type registries — exactly like separate machines.
// `packages` (the project's active packages) add components and hook into every world
// (NetcodeHooks); it must outlive the session.
class PlaySession {
public:
    PlaySession(IGameModule& module, PlaySettings settings, const PackageSet* modules = nullptr);
    ~PlaySession();

    bool start();
    void stop();
    bool running() const { return running_; }

    // Advance by one frame. The server runs fixed ticks (catching up if dt is large);
    // clients update once per frame, like a real game loop.
    void update(float dt);

    ServerHost& server() { return *server_; }
    int clientCount() const { return static_cast<int>(clients_.size()); }
    ClientHost& client(int index) { return *clients_[index]; }
    int addClient();
    void removeClient(int index);

    LoopbackNetwork& network() { return *network_; }
    void setNetworkConditions(const NetConditions& c) { network_->setConditions(c); }
    double time() const { return time_; }
    const ComponentRegistry& components() const { return components_; }
    const RpcRegistry& rpcs() const { return rpcs_; }

private:
    IGameModule& module_;
    const PackageSet* modules_;
    PlaySettings settings_;
    nlohmann::json scene_;  // settings_.sceneJson parsed (null when empty or invalid)
    ComponentRegistry components_;
    RpcRegistry rpcs_;
    std::unique_ptr<LoopbackNetwork> network_;
    std::unique_ptr<ServerHost> server_;
    std::vector<std::unique_ptr<ClientHost>> clients_;
    int nextClientIndex_ = 0;
    double time_ = 0.0;
    double serverAccumulator_ = 0.0;
    bool running_ = false;
};

}  // namespace me

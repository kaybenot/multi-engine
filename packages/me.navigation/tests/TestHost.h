#pragma once
// A map instance without a server process (tests, the benchmark): the IInstanceHost of a process
// that sends nothing anywhere.
#include <memory>

#include "me/replication/MapInstance.h"

namespace me::navtest {

class NullHost final : public IInstanceHost {
public:
    void send(ClientId, Channel, std::span<const uint8_t>) override {}
    void kick(ClientId, std::string_view) override {}
    uint32_t epochOf(ClientId) const override { return 1; }
    bool transfer(ClientId, std::string_view, uint64_t, std::string) override { return false; }
    bool transferTo(ClientId, MapInstanceId, std::string) override { return false; }
    std::vector<InstanceSummary> instanceSummaries() const override { return {}; }
    MapInstanceId openInstance(std::string_view) override { return kNoMapInstance; }
    void closeInstance(MapInstanceId) override {}
    void setLocked(MapInstanceId, bool) override {}
    const MapDefinition* mapDefinition(std::string_view) const override { return nullptr; }
    std::vector<ClientId> clients() const override { return {}; }
    void sendRpcTo(ClientId, RpcId, std::span<const uint8_t>, bool) override {}
};

}  // namespace me::navtest

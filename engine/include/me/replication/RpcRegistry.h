#pragma once
#include <string>
#include <unordered_map>

#include "me/core/Types.h"

namespace me {

enum class RpcDirection : uint8_t { ToServer = 0, ToClient = 1 };  // matches MultiEngine.RpcDirection

struct RpcDesc {
    std::string name;
    RpcId id = 0;
    RpcDirection direction = RpcDirection::ToServer;
};

// Known message types. The engine only routes RPC payloads (opaque bytes) — the game
// (C# generated code or C++) serializes them — but it does validate that a client only
// sends ids that exist and are meant for the server.
class RpcRegistry {
public:
    // id = fnv1a32(name), the same formula the C# source generator uses.
    bool add(std::string name, RpcDirection direction);
    bool add(RpcDesc desc);
    const RpcDesc* find(RpcId id) const;
    size_t count() const { return byId_.size(); }
    uint64_t schemaHash() const;

private:
    std::unordered_map<RpcId, RpcDesc> byId_;
};

}  // namespace me

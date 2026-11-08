#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace me {

using ConnectionId = uint32_t;

// Two delivery guarantees are all the engine needs:
//  - Unreliable: may be lost, duplicated never, may arrive out of order. Used for
//    "latest value wins" state (positions) — a lost packet is fixed by the next one.
//  - Reliable:   always arrives, in order (per connection). Used for events and
//    state that changes rarely but must not be missed (HP, inventory, spawns).
enum class Channel : uint8_t { Unreliable = 0, Reliable = 1 };

struct NetEvent {
    enum class Type : uint8_t { Connected, Disconnected, Message };
    Type type = Type::Message;
    ConnectionId connection = 0;
    Channel channel = Channel::Reliable;
    std::vector<uint8_t> data;
};

// The only thing the engine knows about networking. Implementations:
//  - LoopbackNetwork (in-memory, used by editor play mode and tests, with simulated lag/loss)
//  - EnetServerTransport / EnetClientTransport (UDP, used by the game server and client)
// A server transport sees many connections; a client transport sees exactly one (the server).
class ITransport {
public:
    virtual ~ITransport() = default;
    virtual void send(ConnectionId connection, Channel channel, std::span<const uint8_t> data) = 0;
    // Returns false when there is nothing more to read right now.
    virtual bool poll(NetEvent& out) = 0;
    virtual void disconnect(ConnectionId connection) = 0;
    // Pump socket IO, if the implementation needs it. Called once per host update, before poll().
    virtual void update() {}
    // Push out everything queued by send(). Called at the end of every host update.
    virtual void flush() {}
};

}  // namespace me

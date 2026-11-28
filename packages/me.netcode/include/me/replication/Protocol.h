#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "me/net/BitStream.h"
#include "me/world/ComponentRegistry.h"

namespace me::proto {

// 3: map changes (ChangeMap / Ready / Epoch); 4: authentication (Hello carries a credential,
// Welcome the account, Reject a code) - see me/replication/Auth.h; 5: pause and time scale
// (PauseRequest / SimulationState); 6: network time and the input stream (TimeRequest / TimeResponse,
// InputStream / InputAck; docs/design/realtime-interactions.md); 7: predicted steps (PredictionAck), high-fidelity
// groups (Groups), the time of every movement command; 8: CharacterAck carries the time of the command and the memo of
// what drives the character (me/netcode/MoveDrive.h: root motion of actions)
inline constexpr uint32_t kVersion = 8;

inline constexpr size_t kMaxCredentialBytes = 16 * 1024;  // the credential of a Hello (a JWT, a Steam ticket)

// Every transport message is a sequence of [MsgType:8][body] records terminated by End.
// Batching many records into one message per tick keeps packet count (and overhead) low.
//
// Map changes: a player is in one map instance at a time. The server moves it with ChangeMap
// (a new epoch); the client drops everything it got from the old instance, loads the new map and
// answers Ready. Reliable messages are ordered, so they need nothing more; every unreliable
// message (both ways) starts with an Epoch record, and one of an older epoch is dropped.
enum class Msg : uint8_t {
    End = 0,

    // client -> server
    Hello = 1,      // reliable:   version, schema hash, provider, credential
    Ack = 2,        // unreliable: newest snapshot tick + bitfield of the 32 before it
    RpcToServer = 3,
    Input = 4,      // unreliable: newest movement commands (each one repeated a few times against loss), with the
                    // client's network time of each (the owner's time axis of the history)
    Ready = 5,      // reliable:   epoch: the client loaded the map of ChangeMap
    PauseRequest = 6,  // reliable: u8 paused: the player asks to pause / resume the server
    TimeRequest = 9,   // unreliable: varint t0 (the client's clock, us): answered at once with TimeResponse
    InputStream = 10,  // unreliable: the input stream (me/netcode/InputStream.h ClientInputStream::write)
    ExtensionToServer = 11,  // either: a package's own record: u32 extension id, blob (MapInstance::setExtensionHandler)

    // both ways
    Epoch = 8,      // first record of every unreliable message: the map epoch it belongs to (not a message type
                    // of its own: client -> server types continue at 9)

    // server -> client
    Welcome = 16,          // reliable: client id, tick rate, account id, display name, provider, session ticket
    Reject = 17,           // reliable: code (Auth.h reject::k*), reason, details (JSON or ""), then disconnect
    Spawn = 18,            // reliable: entity, tick, owner flag, all components (full state)
    Despawn = 19,          // reliable: entity
    AddComponent = 20,     // reliable: entity, component (full state)
    RemoveComponent = 21,  // reliable: entity, component
    ReliableUpdate = 22,   // reliable: entity, component, field mask, values
    Snapshot = 23,         // unreliable: tick, then per entity: changed unreliable fields
    RpcToClient = 24,
    CharacterAck = 25,     // unreliable: state of your character after your last processed command, the command's time and
                           // the drive memo after it (varint run, f32 yaw)
    ChangeMap = 26,        // reliable: epoch, map name, map asset id, instance id, the instance's tick
    SimulationState = 27,  // reliable: u8 paused, f32 time scale, u32 the server's tick (on change and after Welcome)
    ServerStats = 28,      // reliable: f32 tick ms, f32 ticks in the last second, f32 target rate, u32 entities, u32 players,
                           // f32 bytes per second per client (only to clients the game chose: IInstanceHost::sendServerStats)
    TimeResponse = 29,     // unreliable: varint t0 (as the request had it), varint the instance's network time
    InputAck = 30,         // unreliable: varuint every input event before this number arrived
    PredictionAck = 31,    // unreliable: entity, varint step, the predicted state after it (PredictedComponents::write)
    Groups = 32,           // reliable: the high-fidelity groups this client sees: count, then id, tier, members (on change)
    Extension = 33,        // either: a package's own record: u32 extension id, blob (ClientHost::setExtensionHandler)
};

// Extension ids of packages: fnv1a32 of the package id ("me.interactions"). Unknown ids are skipped.
inline constexpr size_t kMaxExtensionBytes = 64 * 1024;

// One step of player movement (kCommandRate per second). Quantized the same way on both
// sides, so the client predicts with exactly the values the server will use.
struct MoveCommand {
    uint32_t sequence = 0;
    int64_t time = 0;  // the client's network time when it made the command (0: not synchronized yet)
    int8_t x = 0;  // wanted direction on the ground, -127..127 = -1..1
    int8_t z = 0;
    uint8_t buttons = 0;
    uint16_t facing = 0;  // with kButtonFacing: the yaw to face, 0..65535 = -pi..pi (quantizeYaw)
};
inline constexpr uint8_t kButtonJump = 1;
inline constexpr uint8_t kButtonFacing = 2;  // the command carries a facing (else the character faces where it walks)
inline constexpr int kMaxCommandsPerMessage = 8;  // a lost packet's commands arrive with the next ones

inline int8_t quantizeAxis(float v) {
    if (!std::isfinite(v)) return 0;
    return static_cast<int8_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f));
}
inline float axisValue(int8_t q) { return static_cast<float>(q) / 127.0f; }
inline uint16_t quantizeYaw(float yaw) {
    if (!std::isfinite(yaw)) return 0;
    constexpr float kPi = 3.14159265358979f;
    float t = std::fmod(yaw + kPi, 2.0f * kPi);
    if (t < 0.0f) t += 2.0f * kPi;
    return static_cast<uint16_t>(static_cast<uint32_t>(std::lround(t / (2.0f * kPi) * 65536.0f)) & 0xFFFFu);
}
inline float yawValue(uint16_t q) { return static_cast<float>(q) / 65536.0f * 2.0f * 3.14159265358979f - 3.14159265358979f; }

inline void writeMsg(BitWriter& w, Msg m) { w.writeU8(static_cast<uint8_t>(m)); }

// Field values are encoded per FieldKind (bit-packed, varints, optional quantization).
void writeFields(BitWriter& w, const ComponentDesc& desc, const uint8_t* data, uint64_t mask);
bool readFields(BitReader& r, const ComponentDesc& desc, uint8_t* data, uint64_t mask);

inline void writeMask(BitWriter& w, const ComponentDesc& desc, uint64_t mask) {
    w.writeBits(mask, static_cast<int>(desc.fields.size()));
}
inline uint64_t readMask(BitReader& r, const ComponentDesc& desc) {
    return r.readBits(static_cast<int>(desc.fields.size()));
}

// Bit i set when field i (restricted to `candidates`) differs between a and b.
uint64_t diffFields(const ComponentDesc& desc, const uint8_t* a, const uint8_t* b, uint64_t candidates);
void copyFields(const ComponentDesc& desc, uint8_t* dst, const uint8_t* src, uint64_t mask);

}  // namespace me::proto

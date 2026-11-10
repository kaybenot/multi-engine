#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "me/net/BitStream.h"
#include "me/world/ComponentRegistry.h"

namespace me::proto {

inline constexpr uint32_t kVersion = 2;

// Every transport message is a sequence of [MsgType:8][body] records terminated by End.
// Batching many records into one message per tick keeps packet count (and overhead) low.
enum class Msg : uint8_t {
    End = 0,

    // client -> server
    Hello = 1,      // reliable:   version, schema hash
    Ack = 2,        // unreliable: newest snapshot tick + bitfield of the 32 before it
    RpcToServer = 3,
    Input = 4,      // unreliable: newest movement commands (each one repeated a few times against loss)

    // server -> client
    Welcome = 16,          // reliable: client id, tick rate, current tick
    Reject = 17,           // reliable: reason string, then disconnect
    Spawn = 18,            // reliable: entity, tick, owner flag, all components (full state)
    Despawn = 19,          // reliable: entity
    AddComponent = 20,     // reliable: entity, component (full state)
    RemoveComponent = 21,  // reliable: entity, component
    ReliableUpdate = 22,   // reliable: entity, component, field mask, values
    Snapshot = 23,         // unreliable: tick, then per entity: changed unreliable fields
    RpcToClient = 24,
    CharacterAck = 25,     // unreliable: state of your character after your last processed command
};

// One step of player movement (kCommandRate per second). Quantized the same way on both
// sides, so the client predicts with exactly the values the server will use.
struct MoveCommand {
    uint32_t sequence = 0;
    int8_t x = 0;  // wanted direction on the ground, -127..127 = -1..1
    int8_t z = 0;
    uint8_t buttons = 0;
};
inline constexpr uint8_t kButtonJump = 1;
inline constexpr int kMaxCommandsPerMessage = 8;  // a lost packet's commands arrive with the next ones

inline int8_t quantizeAxis(float v) {
    if (!std::isfinite(v)) return 0;
    return static_cast<int8_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f));
}
inline float axisValue(int8_t q) { return static_cast<float>(q) / 127.0f; }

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

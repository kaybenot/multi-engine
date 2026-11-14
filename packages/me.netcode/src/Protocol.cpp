#include "me/replication/Protocol.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace me::proto {

namespace {
uint64_t loadUnsigned(const uint8_t* p, uint32_t size) {
    switch (size) {
        case 1: return *p;
        case 2: { uint16_t v; std::memcpy(&v, p, 2); return v; }
        case 4: { uint32_t v; std::memcpy(&v, p, 4); return v; }
        default: { uint64_t v; std::memcpy(&v, p, 8); return v; }
    }
}
int64_t loadSigned(const uint8_t* p, uint32_t size) {
    switch (size) {
        case 1: { int8_t v; std::memcpy(&v, p, 1); return v; }
        case 2: { int16_t v; std::memcpy(&v, p, 2); return v; }
        case 4: { int32_t v; std::memcpy(&v, p, 4); return v; }
        default: { int64_t v; std::memcpy(&v, p, 8); return v; }
    }
}
void storeInt(uint8_t* p, uint32_t size, uint64_t bits) {
    // Little-endian truncation works for both signed and unsigned values.
    switch (size) {
        case 1: { uint8_t v = static_cast<uint8_t>(bits); std::memcpy(p, &v, 1); break; }
        case 2: { uint16_t v = static_cast<uint16_t>(bits); std::memcpy(p, &v, 2); break; }
        case 4: { uint32_t v = static_cast<uint32_t>(bits); std::memcpy(p, &v, 4); break; }
        default: std::memcpy(p, &bits, 8); break;
    }
}

void writeFloat32(BitWriter& w, const FieldDesc& f, const uint8_t* p) {
    float v;
    std::memcpy(&v, p, 4);
    if (f.quantBits && (f.flags & kFieldAngle)) w.writeQuantizedWrapped(v, f.quantMin, f.quantMax, f.quantBits);
    else if (f.quantBits) w.writeQuantized(v, f.quantMin, f.quantMax, f.quantBits);
    else w.writeFloat(v);
}
void readFloat32(BitReader& r, const FieldDesc& f, uint8_t* p) {
    float v = f.quantBits ? r.readQuantized(f.quantMin, f.quantMax, f.quantBits) : r.readFloat();
    std::memcpy(p, &v, 4);
}

// "Smallest three": the largest component (by magnitude) is left out - it follows from the other
// three, which all lie in [-1/sqrt2, 1/sqrt2] - and the sign is chosen so it is positive (q and -q
// are the same rotation). 2 bits for its index + 3 x bits: 32 bits with the default 10.
constexpr float kQuatRange = 0.70710678f;
int quatBits(const FieldDesc& f) { return f.quantBits ? f.quantBits : 10; }

void writeQuat(BitWriter& w, const FieldDesc& f, const uint8_t* p) {
    float q[4];
    std::memcpy(q, p, 16);
    float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(len > 1e-6f) || !std::isfinite(len)) {
        q[0] = q[1] = q[2] = 0.0f;
        q[3] = 1.0f;
        len = 1.0f;
    }
    int largest = 0;
    for (int i = 1; i < 4; ++i)
        if (std::abs(q[i]) > std::abs(q[largest])) largest = i;
    const float k = (q[largest] < 0.0f ? -1.0f : 1.0f) / len;
    w.writeBits(static_cast<uint64_t>(largest), 2);
    for (int i = 0; i < 4; ++i)
        if (i != largest) w.writeQuantized(q[i] * k, -kQuatRange, kQuatRange, quatBits(f));
}

void readQuat(BitReader& r, const FieldDesc& f, uint8_t* p) {
    const int largest = static_cast<int>(r.readBits(2));
    float q[4];
    float sum = 0.0f;
    for (int i = 0; i < 4; ++i) {
        if (i == largest) continue;
        q[i] = r.readQuantized(-kQuatRange, kQuatRange, quatBits(f));
        sum += q[i] * q[i];
    }
    q[largest] = std::sqrt(std::max(0.0f, 1.0f - sum));
    const float len = std::sqrt(sum + q[largest] * q[largest]);
    for (float& c : q) c /= len;
    std::memcpy(p, q, 16);
}
}  // namespace

void writeFields(BitWriter& w, const ComponentDesc& desc, const uint8_t* data, uint64_t mask) {
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        if (!(mask & (uint64_t{1} << i))) continue;
        const FieldDesc& f = desc.fields[i];
        const uint8_t* p = data + f.offset;
        switch (f.kind) {
            case FieldKind::Bool: w.writeBool(*p != 0); break;
            case FieldKind::Int: w.writeVarInt(loadSigned(p, f.size)); break;
            case FieldKind::UInt: w.writeVarUInt(loadUnsigned(p, f.size)); break;
            case FieldKind::Float:
                if (f.size == 8) w.writeBits(loadUnsigned(p, 8), 64);
                else writeFloat32(w, f, p);
                break;
            case FieldKind::Vec3:
                for (int axis = 0; axis < 3; ++axis) writeFloat32(w, f, p + axis * 4);
                break;
            case FieldKind::Asset: w.writeBits(loadUnsigned(p, 8), 64); break;
            case FieldKind::Quat: writeQuat(w, f, p); break;
            case FieldKind::String: {
                size_t len = strnlen(reinterpret_cast<const char*>(p), f.size - 1);
                w.writeString(std::string_view(reinterpret_cast<const char*>(p), len));
                break;
            }
            case FieldKind::Raw:
            default: w.writeBytes(p, f.size); break;
        }
    }
}

bool readFields(BitReader& r, const ComponentDesc& desc, uint8_t* data, uint64_t mask) {
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        if (!(mask & (uint64_t{1} << i))) continue;
        const FieldDesc& f = desc.fields[i];
        uint8_t* p = data + f.offset;
        switch (f.kind) {
            case FieldKind::Bool: *p = r.readBool() ? 1 : 0; break;
            case FieldKind::Int: storeInt(p, f.size, static_cast<uint64_t>(r.readVarInt())); break;
            case FieldKind::UInt: storeInt(p, f.size, r.readVarUInt()); break;
            case FieldKind::Float:
                if (f.size == 8) storeInt(p, 8, r.readBits(64));
                else readFloat32(r, f, p);
                break;
            case FieldKind::Vec3:
                for (int axis = 0; axis < 3; ++axis) readFloat32(r, f, p + axis * 4);
                break;
            case FieldKind::Asset: storeInt(p, 8, r.readBits(64)); break;
            case FieldKind::Quat: readQuat(r, f, p); break;
            case FieldKind::String: {
                std::string text = r.readString(f.size - 1);
                std::memset(p, 0, f.size);
                std::memcpy(p, text.data(), text.size());
                break;
            }
            case FieldKind::Raw:
            default: r.readBytes(p, f.size); break;
        }
        if (!r.ok()) return false;
    }
    return r.ok();
}

uint64_t diffFields(const ComponentDesc& desc, const uint8_t* a, const uint8_t* b, uint64_t candidates) {
    uint64_t result = 0;
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        uint64_t bit = uint64_t{1} << i;
        if (!(candidates & bit)) continue;
        const FieldDesc& f = desc.fields[i];
        if (std::memcmp(a + f.offset, b + f.offset, f.size) != 0) result |= bit;
    }
    return result;
}

void copyFields(const ComponentDesc& desc, uint8_t* dst, const uint8_t* src, uint64_t mask) {
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        if (!(mask & (uint64_t{1} << i))) continue;
        const FieldDesc& f = desc.fields[i];
        std::memcpy(dst + f.offset, src + f.offset, f.size);
    }
}

}  // namespace me::proto

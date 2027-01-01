#include "me/replication/Protocol.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "me/assets/AssetAliases.h"
#include "me/core/Curve.h"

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

// A place in the world: quantized from its exact value (a float would lose the steps of a far one). Without
// quantization the floats go as they are, the rest too.
void storeWorldPosition(const FieldDesc& f, uint8_t* p, const uint64_t (&q)[3]) {
    double v[3];
    for (int i = 0; i < 3; ++i) v[i] = BitWriter::dequantizeExact(q[i], f.quantMin, f.quantMax, f.quantBits);
    const WorldPosition at = WorldPosition::at(v[0], v[1], v[2]);
    std::memcpy(p, &at, sizeof(at));
}
void writeWorldPosition(BitWriter& w, const FieldDesc& f, const uint8_t* p) {
    WorldPosition at;
    std::memcpy(&at, p, sizeof(at));
    if (!f.quantBits) {
        for (float v : {at.x, at.y, at.z, at.rest.x, at.rest.y, at.rest.z}) w.writeFloat(v);
        return;
    }
    for (double v : {at.exactX(), at.exactY(), at.exactZ()}) w.writeBits(BitWriter::quantize(v, f.quantMin, f.quantMax, f.quantBits), f.quantBits);
}
void readWorldPosition(BitReader& r, const FieldDesc& f, uint8_t* p) {
    if (!f.quantBits) {
        WorldPosition at;
        for (float* v : {&at.x, &at.y, &at.z, &at.rest.x, &at.rest.y, &at.rest.z}) *v = r.readFloat();
        std::memcpy(p, &at, sizeof(at));
        return;
    }
    uint64_t q[3];
    for (uint64_t& v : q) v = r.readBits(f.quantBits);
    storeWorldPosition(f, p, q);
}

// "Smallest three": the largest component (by magnitude) is left out - it follows from the other
// three, which all lie in [-1/sqrt2, 1/sqrt2] - and the sign is chosen so it is positive (q and -q
// are the same rotation). 2 bits for its index + 3 x bits: 32 bits with the default 10.
constexpr float kQuatRange = 0.70710678f;
constexpr int kSendIntervalBits = 3;
constexpr uint32_t kLongSendInterval = (1u << kSendIntervalBits) - 1;  // the value that says "a varint follows"
int quatBits(const FieldDesc& f) { return f.quantBits ? f.quantBits : 10; }
// The end of the range so that one of the steps is exactly 0: something level stays level on clients (a large floor
// tilted by half a step would be centimeters off at its far end, and with it what drives or walks on it there).
float quatMax(int bits) {
    const float half = static_cast<float>((1u << (bits - 1)) - 1);
    return kQuatRange * (half + 1.0f) / half;
}

// What is sent of a rotation: which component is left out, then the steps of the other three.
std::array<uint64_t, 4> packedQuat(const FieldDesc& f, const uint8_t* p) {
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
    std::array<uint64_t, 4> out{static_cast<uint64_t>(largest)};
    size_t n = 1;
    for (int i = 0; i < 4; ++i)
        if (i != largest) out[n++] = BitWriter::quantize(q[i] * k, -kQuatRange, quatMax(quatBits(f)), quatBits(f));
    return out;
}

void writeQuat(BitWriter& w, const FieldDesc& f, const uint8_t* p) {
    const std::array<uint64_t, 4> packed = packedQuat(f, p);
    w.writeBits(packed[0], 2);
    for (size_t i = 1; i < packed.size(); ++i) w.writeBits(packed[i], quatBits(f));
}

void readQuat(BitReader& r, const FieldDesc& f, uint8_t* p) {
    const int largest = static_cast<int>(r.readBits(2));
    float q[4];
    float sum = 0.0f;
    for (int i = 0; i < 4; ++i) {
        if (i == largest) continue;
        q[i] = r.readQuantized(-kQuatRange, quatMax(quatBits(f)), quatBits(f));
        if (std::abs(q[i]) < 1.0e-6f) q[i] = 0.0f;
        sum += q[i] * q[i];
    }
    q[largest] = std::sqrt(std::max(0.0f, 1.0f - sum));
    const float len = std::sqrt(sum + q[largest] * q[largest]);
    for (float& c : q) c /= len;
    std::memcpy(p, q, 16);
}
// A curve goes with its keys (its number is of this process only): what follows from the others is left out.
void writeCurve(BitWriter& w, const Curve& c) {
    w.writeVarUInt(c.keys.size());
    if (c.keys.empty()) return;
    w.writeBits(static_cast<uint64_t>(c.before), 2);
    w.writeBits(static_cast<uint64_t>(c.after), 2);
    for (const CurveKey& k : c.keys) {
        w.writeFloat(k.time);
        w.writeFloat(k.value);
        w.writeBits(static_cast<uint64_t>(k.interpolation), 2);
        w.writeBits(static_cast<uint64_t>(k.tangent), 2);
        if (k.tangent != CurveTangent::Free && k.tangent != CurveTangent::Broken) continue;
        w.writeFloat(k.inTangent);
        w.writeFloat(k.outTangent);
        w.writeFloat(k.inWeight);
        w.writeFloat(k.outWeight);
    }
}

bool readCurve(BitReader& r, uint8_t* p) {
    constexpr size_t kSmallestKey = 68;  // bits
    const uint64_t count = r.readVarUInt();
    if (!r.ok() || count > r.bitsRemaining() / kSmallestKey) {
        r.fail();
        return false;
    }
    Curve c;
    if (count > 0) {
        c.before = static_cast<CurveWrap>(r.readBits(2));
        c.after = static_cast<CurveWrap>(r.readBits(2));
    }
    c.keys.resize(static_cast<size_t>(count));
    for (CurveKey& k : c.keys) {
        k.time = r.readFloat();
        k.value = r.readFloat();
        k.interpolation = static_cast<CurveInterpolation>(r.readBits(2));
        k.tangent = static_cast<CurveTangent>(r.readBits(2));
        if (k.tangent != CurveTangent::Free && k.tangent != CurveTangent::Broken) continue;
        k.inTangent = r.readFloat();
        k.outTangent = r.readFloat();
        k.inWeight = r.readFloat();
        k.outWeight = r.readFloat();
    }
    if (!r.ok()) return false;
    storeInt(p, 8, internCurve(std::move(c)));
    return true;
}

// Long raw fields are lists (the points of a Spline): only what is used of them, without the zeros at the end.
constexpr uint32_t kWholeRaw = 32;
void writeRaw(BitWriter& w, const uint8_t* p, uint32_t size) {
    uint32_t used = size;
    if (size > kWholeRaw) {
        while (used && !p[used - 1]) --used;
        w.writeVarUInt(used);
    }
    w.writeBytes(p, used);
}
void readRaw(BitReader& r, uint8_t* p, uint32_t size) {
    uint32_t used = size;
    if (size > kWholeRaw) {
        used = static_cast<uint32_t>(std::min<uint64_t>(r.readVarUInt(), size));
        std::memset(p + used, 0, size - used);
    }
    r.readBytes(p, used);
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
                if (isWorldPosition(f)) {
                    writeWorldPosition(w, f, p);
                    break;
                }
                for (int axis = 0; axis < 3; ++axis) writeFloat32(w, f, p + axis * 4);
                break;
            case FieldKind::Asset: w.writeBits(originalAsset(loadUnsigned(p, 8)), 64); break;  // (a changed copy exists on this side only)
            case FieldKind::Quat: writeQuat(w, f, p); break;
            case FieldKind::String: {
                size_t len = strnlen(reinterpret_cast<const char*>(p), f.size - 1);
                w.writeString(std::string_view(reinterpret_cast<const char*>(p), len));
                break;
            }
            case FieldKind::Curve: writeCurve(w, curveOf(loadUnsigned(p, 8))); break;
            case FieldKind::Raw:
            default: writeRaw(w, p, f.size); break;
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
                if (isWorldPosition(f)) {
                    readWorldPosition(r, f, p);
                    break;
                }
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
            case FieldKind::Curve: readCurve(r, p); break;
            case FieldKind::Raw:
            default: readRaw(r, p, f.size); break;
        }
        if (!r.ok()) return false;
    }
    return r.ok();
}

namespace {
// The values of a quantized field are the same once they are sent: what trembles by less than a step (a body at rest and
// everything attached to it) did not change for a client.
bool sameWhenSent(const FieldDesc& f, const uint8_t* a, const uint8_t* b) {
    if (f.kind == FieldKind::Quat) return packedQuat(f, a) == packedQuat(f, b);
    if ((f.kind != FieldKind::Float && f.kind != FieldKind::Vec3) || deltaLanes(f) == 0) return false;
    int64_t la[3], lb[3];
    fieldLanes(f, a, la);
    fieldLanes(f, b, lb);
    return std::equal(la, la + deltaLanes(f), lb);
}
}  // namespace

uint64_t diffFields(const ComponentDesc& desc, const uint8_t* a, const uint8_t* b, uint64_t candidates) {
    uint64_t result = 0;
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        uint64_t bit = uint64_t{1} << i;
        if (!(candidates & bit)) continue;
        const FieldDesc& f = desc.fields[i];
        if (std::memcmp(a + f.offset, b + f.offset, f.size) != 0 && !sameWhenSent(f, a + f.offset, b + f.offset)) result |= bit;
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

// ---------------------------------------------------------------- delta compression

namespace {
bool quantizedFloat(const FieldDesc& f) { return f.quantBits > 0 && f.quantBits < 64 && (isWorldPosition(f) || f.size == (f.kind == FieldKind::Vec3 ? 12u : 4u)); }

// How many bits the longest difference of a lane can need (zigzag), and how many bits that length takes.
int maxDeltaBits(const FieldDesc& f) {
    if (f.kind == FieldKind::Int || f.kind == FieldKind::UInt) return std::min<int>(64, static_cast<int>(f.size) * 8 + 1);
    return std::min(64, f.quantBits + 1);
}
int bitWidth(uint64_t v) {
    int n = 0;
    while (v) {
        ++n;
        v >>= 1;
    }
    return n;
}
int lengthBits(const FieldDesc& f) { return bitWidth(static_cast<uint64_t>(maxDeltaBits(f))); }

uint64_t zigzag(int64_t d) { return (static_cast<uint64_t>(d) << 1) ^ static_cast<uint64_t>(d >> 63); }
int64_t unzigzag(uint64_t z) { return static_cast<int64_t>((z >> 1) ^ (~(z & 1) + 1)); }

// The difference current - base of one lane. Angles wrap: the shorter way round.
int64_t laneDelta(const FieldDesc& f, int64_t current, int64_t base) {
    if (f.kind != FieldKind::Int && f.kind != FieldKind::UInt && (f.flags & kFieldAngle)) {
        const uint64_t period = uint64_t{1} << f.quantBits;
        uint64_t d = (static_cast<uint64_t>(current) - static_cast<uint64_t>(base)) & (period - 1);
        return d >= period / 2 ? static_cast<int64_t>(d) - static_cast<int64_t>(period) : static_cast<int64_t>(d);
    }
    return static_cast<int64_t>(static_cast<uint64_t>(current) - static_cast<uint64_t>(base));
}
int64_t laneApply(const FieldDesc& f, int64_t base, int64_t delta) {
    const uint64_t sum = static_cast<uint64_t>(base) + static_cast<uint64_t>(delta);
    if (f.kind == FieldKind::Int || f.kind == FieldKind::UInt) return static_cast<int64_t>(sum);
    const uint64_t maxQ = (uint64_t{1} << f.quantBits) - 1;
    if (f.flags & kFieldAngle) return static_cast<int64_t>(sum & maxQ);
    return std::clamp<int64_t>(static_cast<int64_t>(sum), 0, static_cast<int64_t>(maxQ));
}

// The lanes into the field's bytes (what readFields would have stored for them).
void setFieldLanes(const FieldDesc& f, uint8_t* p, const int64_t* lanes) {
    switch (f.kind) {
        case FieldKind::Int:
        case FieldKind::UInt: storeInt(p, f.size, static_cast<uint64_t>(lanes[0])); break;
        case FieldKind::Float:
        case FieldKind::Vec3: {
            const int n = f.kind == FieldKind::Vec3 ? 3 : 1;
            if (isWorldPosition(f)) {
                const uint64_t q[3] = {static_cast<uint64_t>(lanes[0]), static_cast<uint64_t>(lanes[1]), static_cast<uint64_t>(lanes[2])};
                storeWorldPosition(f, p, q);
                break;
            }
            for (int i = 0; i < n; ++i) {
                const float v = BitWriter::dequantize(static_cast<uint64_t>(lanes[i]), f.quantMin, f.quantMax, f.quantBits);
                std::memcpy(p + i * 4, &v, 4);
            }
            break;
        }
        default: break;
    }
}

// A field's full encoding (as writeFields), read as lanes.
void readFullLanes(BitReader& r, const FieldDesc& f, int64_t* lanes) {
    switch (f.kind) {
        case FieldKind::Int: lanes[0] = r.readVarInt(); break;
        case FieldKind::UInt: lanes[0] = static_cast<int64_t>(r.readVarUInt()); break;
        default:
            for (int i = 0; i < deltaLanes(f); ++i) lanes[i] = static_cast<int64_t>(r.readBits(f.quantBits));
            break;
    }
}

// Bits of the field's full encoding.
size_t fullBits(const FieldDesc& f, const int64_t* lanes) {
    auto varint = [](uint64_t v) {
        size_t bytes = 1;
        while (v >>= 7) ++bytes;
        return bytes * 8;
    };
    switch (f.kind) {
        case FieldKind::Int: return varint(zigzag(lanes[0]));
        case FieldKind::UInt: return varint(static_cast<uint64_t>(lanes[0]));
        default: return static_cast<size_t>(deltaLanes(f)) * static_cast<size_t>(f.quantBits);
    }
}
}  // namespace

void writeSendInterval(BitWriter& w, uint32_t interval) {
    const uint32_t extra = std::max<uint32_t>(1, interval) - 1;
    w.writeBits(std::min(extra, kLongSendInterval), kSendIntervalBits);
    if (extra >= kLongSendInterval) w.writeVarUInt(extra - kLongSendInterval);
}

uint32_t readSendInterval(BitReader& r) {
    uint64_t extra = r.readBits(kSendIntervalBits);
    if (extra == kLongSendInterval) extra += r.readVarUInt();
    return static_cast<uint32_t>(std::min<uint64_t>(extra, UINT32_MAX - 1)) + 1;
}

int deltaLanes(const FieldDesc& f) {
    switch (f.kind) {
        case FieldKind::Int:
        case FieldKind::UInt: return f.size == 1 || f.size == 2 || f.size == 4 || f.size == 8 ? 1 : 0;
        case FieldKind::Float: return quantizedFloat(f) ? 1 : 0;
        case FieldKind::Vec3: return quantizedFloat(f) ? 3 : 0;
        default: return 0;
    }
}

int deltaLaneCount(const ComponentDesc& desc) {
    int n = 0;
    for (const FieldDesc& f : desc.fields) n += deltaLanes(f);
    return n;
}

void fieldLanes(const FieldDesc& f, const uint8_t* p, int64_t* lanes) {
    switch (f.kind) {
        case FieldKind::Int: lanes[0] = loadSigned(p, f.size); break;
        case FieldKind::UInt: lanes[0] = static_cast<int64_t>(loadUnsigned(p, f.size)); break;
        case FieldKind::Float:
        case FieldKind::Vec3:
            if (isWorldPosition(f)) {
                WorldPosition at;
                std::memcpy(&at, p, sizeof(at));
                const double v[3] = {at.exactX(), at.exactY(), at.exactZ()};
                for (int i = 0; i < 3; ++i) lanes[i] = static_cast<int64_t>(BitWriter::quantize(v[i], f.quantMin, f.quantMax, f.quantBits));
                break;
            }
            for (int i = 0; i < deltaLanes(f); ++i) {
                float v;
                std::memcpy(&v, p + i * 4, 4);
                if (f.flags & kFieldAngle) v = BitWriter::wrapToRange(v, f.quantMin, f.quantMax);
                lanes[i] = static_cast<int64_t>(BitWriter::quantize(v, f.quantMin, f.quantMax, f.quantBits));
            }
            break;
        default: break;
    }
}

uint32_t writeSnapshotFields(BitWriter& w, const ComponentDesc& desc, const uint8_t* data, uint64_t mask, const DeltaBaseline& baseline) {
    uint32_t deltas = 0;
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        const uint64_t bit = uint64_t{1} << i;
        if (!(mask & bit)) continue;
        const FieldDesc& f = desc.fields[i];
        const int n = deltaLanes(f);
        if (n == 0) {
            writeFields(w, desc, data, bit);
            continue;
        }
        const Tick base = baseline.acked && baseline.fieldTicks ? baseline.fieldTicks[i] : 0;
        const Tick age = baseline.now - base;
        if (base != 0 && age >= 1 && age < kDeltaWindow) {
            int64_t current[3], acked[3];
            uint64_t z[3];
            fieldLanes(f, data + f.offset, current);
            fieldLanes(f, baseline.acked + f.offset, acked);
            int length = 0;
            for (int l = 0; l < n; ++l) {
                z[l] = zigzag(laneDelta(f, current[l], acked[l]));
                length = std::max(length, bitWidth(z[l]));
            }
            const size_t deltaBits = kDeltaAgeBits + static_cast<size_t>(lengthBits(f)) + static_cast<size_t>(n) * static_cast<size_t>(length);
            if (length <= maxDeltaBits(f) && deltaBits < fullBits(f, current)) {
                w.writeBool(true);
                w.writeBits(age, kDeltaAgeBits);
                w.writeBits(static_cast<uint64_t>(length), lengthBits(f));
                for (int l = 0; l < n; ++l) w.writeBits(z[l], length);
                ++deltas;
                continue;
            }
        }
        w.writeBool(false);
        writeFields(w, desc, data, bit);
    }
    return deltas;
}

bool readSnapshotFields(BitReader& r, const ComponentDesc& desc, uint8_t* data, uint64_t mask, Tick tick, DeltaHistory* history, bool record,
                        uint64_t* missing) {
    const int laneCount = history ? deltaLaneCount(desc) : 0;
    DeltaHistory::Entry* entry = nullptr;
    if (history && record && laneCount > 0) {
        if (history->lanes.size() != static_cast<size_t>(laneCount) * kDeltaWindow) history->lanes.assign(static_cast<size_t>(laneCount) * kDeltaWindow, 0);
        entry = &history->entries[tick % kDeltaWindow];
        if (entry->tick != tick) *entry = DeltaHistory::Entry{tick, 0};
        history->newest = std::max(history->newest, tick);
    }
    int laneOffset = 0;
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        const uint64_t bit = uint64_t{1} << i;
        const FieldDesc& f = desc.fields[i];
        const int n = deltaLanes(f);
        const int offset = laneOffset;
        laneOffset += n;
        if (!(mask & bit)) continue;
        if (n == 0) {
            if (!readFields(r, desc, data, bit)) return false;
            continue;
        }
        int64_t lanes[3] = {0, 0, 0};
        bool known = true;
        if (r.readBool()) {
            const Tick age = static_cast<Tick>(r.readBits(kDeltaAgeBits));
            const int length = static_cast<int>(r.readBits(lengthBits(f)));
            if (!r.ok() || age == 0 || length > maxDeltaBits(f)) {
                r.fail();
                return false;
            }
            int64_t deltas[3];
            for (int l = 0; l < n; ++l) deltas[l] = unzigzag(r.readBits(length));
            if (!r.ok()) return false;
            const Tick base = tick - age;
            const DeltaHistory::Entry* from = history ? &history->entries[base % kDeltaWindow] : nullptr;
            known = from && from->tick == base && (from->mask & bit) && laneCount > 0 &&
                    history->lanes.size() == static_cast<size_t>(laneCount) * kDeltaWindow;
            if (known) {
                const int64_t* old = history->lanes.data() + static_cast<size_t>(base % kDeltaWindow) * laneCount + offset;
                for (int l = 0; l < n; ++l) lanes[l] = laneApply(f, old[l], deltas[l]);
            }
        } else {
            readFullLanes(r, f, lanes);
            if (!r.ok()) return false;
        }
        if (!known) {
            if (missing) *missing |= bit;
            continue;
        }
        setFieldLanes(f, data + f.offset, lanes);
        if (entry) {
            std::memcpy(history->lanes.data() + static_cast<size_t>(tick % kDeltaWindow) * laneCount + offset, lanes, sizeof(int64_t) * n);
            entry->mask |= bit;
        }
    }
    return r.ok();
}

}  // namespace me::proto

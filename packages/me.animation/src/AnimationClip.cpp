#include "me/animation/AnimationClip.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

#include "BinaryIO.h"

namespace me::anim {

namespace {
constexpr uint32_t kMagic = 0x4E41454D;  // "MEAN"
constexpr uint32_t kMaxFrames = 1u << 20;

// bone track channels: animated (one key per frame) / absent (version 3: the clip leaves it alone)
enum TrackBits : uint8_t { kAnimatedT = 1, kAnimatedR = 2, kAnimatedS = 4, kAbsentT = 8, kAbsentR = 16, kAbsentS = 32 };

const char* const kTypeNames[] = {"float", "axis", "vec3", "quat", "bool", "int", "uint", "asset"};
const char* const kSideNames[] = {"auto", "client", "server", "both"};

// Key i of a channel that has either one key or one per frame.
template <class T>
const T& key(const std::vector<T>& keys, uint32_t i) {
    return keys.size() == 1 ? keys[0] : keys[i];
}

bool channelSizeOk(size_t n, uint32_t frames) { return n <= 1 || n == frames; }

// ---- compressed bone keys (file version 6)
enum ChannelEncoding : uint8_t { kRawKeys = 0, kReducedKeys = 1 };
constexpr float kSmallest = 0.70710678f;  // the three smallest components of a unit quaternion lie in [-1/sqrt2, 1/sqrt2]
constexpr uint32_t kRotationBits = 15;
constexpr float kRotationSteps = static_cast<float>((1u << kRotationBits) - 1);
constexpr size_t kMaxSegment = 512;  // frames between two kept keys at most (bounds the encoder's work)

void varint(Writer& w, uint32_t v) {
    while (v >= 0x80) {
        w.u8(static_cast<uint8_t>(v | 0x80));
        v >>= 7;
    }
    w.u8(static_cast<uint8_t>(v));
}
uint32_t varint(Reader& r) {
    uint32_t v = 0;
    for (int shift = 0; shift < 35 && r.ok(); shift += 7) {
        const uint8_t b = r.u8();
        v |= static_cast<uint32_t>(b & 0x7F) << shift;
        if (!(b & 0x80)) break;
    }
    return v;
}

// "Smallest three": the index of the largest component (2 bits) and the other three in 15 bits each, the largest made
// positive (q and -q are the same rotation).
uint64_t packRotation(Quat q) {
    q = normalize(q);
    float c[4] = {q.x, q.y, q.z, q.w};
    uint32_t largest = 0;
    for (uint32_t i = 1; i < 4; ++i)
        if (std::fabs(c[i]) > std::fabs(c[largest])) largest = i;
    const float sign = c[largest] < 0.0f ? -1.0f : 1.0f;
    uint64_t bits = largest;
    int shift = 2;
    for (uint32_t i = 0; i < 4; ++i) {
        if (i == largest) continue;
        const float v = std::clamp(c[i] * sign, -kSmallest, kSmallest);
        const auto n = static_cast<uint64_t>(std::lround((v + kSmallest) / (2.0f * kSmallest) * kRotationSteps));
        bits |= n << shift;
        shift += static_cast<int>(kRotationBits);
    }
    return bits;
}
// A packed rotation as it is stored: the three kept components and the dropped one (never negative).
struct SmallestThree {
    float x, y, z, dropped;
    uint32_t largest;  // which component was dropped
};
SmallestThree unpackSmallest(uint64_t bits) {
    constexpr uint64_t kMask = (1u << kRotationBits) - 1;
    constexpr float kScale = 2.0f * kSmallest / kRotationSteps;
    auto part = [&](uint32_t i) { return static_cast<float>(static_cast<int32_t>((bits >> (2 + i * kRotationBits)) & kMask)) * kScale - kSmallest; };
    const float x = part(0), y = part(1), z = part(2);
    return {x, y, z, std::sqrt(std::max(0.0f, 1.0f - (x * x + y * y + z * z))), static_cast<uint32_t>(bits & 3u)};
}
// Each component in its place (a table: what is dropped is as good as random, a branch on it would be mispredicted).
Quat placeSmallest(const SmallestThree& s) {
    static constexpr uint8_t kPlace[4][3] = {{1, 2, 3}, {0, 2, 3}, {0, 1, 3}, {0, 1, 2}};
    float c[4];
    c[kPlace[s.largest][0]] = s.x;
    c[kPlace[s.largest][1]] = s.y;
    c[kPlace[s.largest][2]] = s.z;
    c[s.largest] = s.dropped;
    return Quat{c[0], c[1], c[2], c[3]};
}
Quat unpackRotation(uint64_t bits) { return normalize(placeSmallest(unpackSmallest(bits))); }
// nlerp of two packed rotations. Keys next to each other nearly always dropped the same component: they are blended as
// they are stored, and the result is put in place once.
Quat blendPacked(uint64_t a, uint64_t b, float t) {
    const SmallestThree p = unpackSmallest(a), q = unpackSmallest(b);
    if (p.largest != q.largest) return nlerp(placeSmallest(p), placeSmallest(q), t);
    const float sign = p.x * q.x + p.y * q.y + p.z * q.z + p.dropped * q.dropped < 0.0f ? -1.0f : 1.0f;
    const float u = 1.0f - t, v = t * sign;
    SmallestThree m{p.x * u + q.x * v, p.y * u + q.y * v, p.z * u + q.z * v, p.dropped * u + q.dropped * v, p.largest};
    const float scale = 1.0f / std::sqrt(m.x * m.x + m.y * m.y + m.z * m.z + m.dropped * m.dropped);
    m.x *= scale, m.y *= scale, m.z *= scale, m.dropped *= scale;
    return placeSmallest(m);
}

// How far apart two keys of a channel are, in the unit of its tolerance.
// (from the vector part of the difference: acos of a dot product near 1 is too coarse in floats for small angles)
float rotationError(const Quat& a, const Quat& b) {
    const Quat d = conjugate(normalize(a)) * normalize(b);
    return 2.0f * std::asin(std::min(1.0f, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z)));
}
float vectorError(const Vec3& a, const Vec3& b) { return std::max({std::fabs(a.x - b.x), std::fabs(a.y - b.y), std::fabs(a.z - b.z)}); }
Quat interpolate(const Quat& a, const Quat& b, float t) { return nlerp(a, b, t); }
Vec3 interpolate(const Vec3& a, const Vec3& b, float t) { return lerp(a, b, t); }
float errorOf(const Quat& a, const Quat& b) { return rotationError(a, b); }
float errorOf(const Vec3& a, const Vec3& b) { return vectorError(a, b); }

// The frames to keep of a channel whose keys came back as `decoded` (quantized): the first, the last, and in between
// as few as linear interpolation between kept ones needs to stay within `tolerance` of `original` on every frame.
template <class T>
std::vector<uint32_t> keptFrames(const std::vector<T>& original, const std::vector<T>& decoded, float tolerance) {
    const size_t n = original.size();
    std::vector<uint32_t> keep{0};
    size_t s = 0;
    while (s + 1 < n) {
        size_t best = s + 1;
        for (size_t e = s + 2; e < n && e - s <= kMaxSegment; ++e) {
            bool ok = true;
            for (size_t k = s + 1; k < e && ok; ++k) {
                const float t = static_cast<float>(k - s) / static_cast<float>(e - s);
                ok = errorOf(interpolate(decoded[s], decoded[e], t), original[k]) <= tolerance;
            }
            if (!ok) break;
            best = e;
        }
        keep.push_back(static_cast<uint32_t>(best));
        s = best;
    }
    return keep;
}

// One key per frame again from the kept keys (linear between them, as sampleClip blends frames).
template <class T>
bool expandKeys(const std::vector<uint32_t>& frames, const std::vector<T>& keys, uint32_t frameCount, std::vector<T>& out) {
    if (frames.size() != keys.size() || frames.size() < 2 || frames.front() != 0 || frames.back() + 1 != frameCount) return false;
    out.resize(frameCount);
    for (size_t i = 0; i + 1 < frames.size(); ++i) {
        const uint32_t a = frames[i], b = frames[i + 1];
        if (b <= a) return false;
        for (uint32_t f = a; f < b; ++f) out[f] = interpolate(keys[i], keys[i + 1], static_cast<float>(f - a) / static_cast<float>(b - a));
    }
    out[frameCount - 1] = keys.back();
    return true;
}

void writeFrames(Writer& w, const std::vector<uint32_t>& frames) {
    w.u32(static_cast<uint32_t>(frames.size()));
    for (size_t i = 1; i < frames.size(); ++i) varint(w, frames[i] - frames[i - 1]);
}
bool readFrames(Reader& r, uint32_t frameCount, std::vector<uint32_t>& frames) {
    const uint32_t n = r.u32();
    if (!r.ok() || n < 2 || n > frameCount) return false;
    frames.resize(n);
    frames[0] = 0;
    for (uint32_t i = 1; i < n; ++i) frames[i] = frames[i - 1] + varint(r);
    return r.ok();
}

// An animated rotation channel: reduced keys when the tolerance allows, else every frame as floats.
void writeRotations(Writer& w, const std::vector<Quat>& keys, const ClipCompression& c, ClipCompressionStats& stats) {
    stats.frames += keys.size();
    stats.rawBytes += keys.size() * sizeof(Quat);
    const size_t before = w.size();
    if (!c.enabled) {
        w.u8(kRawKeys);
        for (Quat q : keys) w.quat(q);
        stats.keptKeys += keys.size();
    } else {
        std::vector<uint64_t> packed(keys.size());
        std::vector<Quat> decoded(keys.size());
        for (size_t i = 0; i < keys.size(); ++i) decoded[i] = unpackRotation(packed[i] = packRotation(keys[i]));
        const std::vector<uint32_t> frames = keptFrames(keys, decoded, c.rotation);
        w.u8(kReducedKeys);
        writeFrames(w, frames);
        for (uint32_t f : frames) {
            const uint64_t b = packed[f];
            w.u16(static_cast<uint16_t>(b)), w.u16(static_cast<uint16_t>(b >> 16)), w.u16(static_cast<uint16_t>(b >> 32));
        }
        stats.keptKeys += frames.size();
    }
    stats.writtenBytes += w.size() - before;
}

// An animated translation or scale channel: 16 bits an axis within the channel's range (raw floats when that is
// coarser than the tolerance: a very long range).
void writeVectors(Writer& w, const std::vector<Vec3>& keys, bool enabled, float tolerance, ClipCompressionStats& stats) {
    stats.frames += keys.size();
    stats.rawBytes += keys.size() * sizeof(Vec3);
    const size_t before = w.size();
    Vec3 lo = keys[0], hi = keys[0];
    for (const Vec3& v : keys) {
        lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
        hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
    }
    const Vec3 step{(hi.x - lo.x) / 65535.0f, (hi.y - lo.y) / 65535.0f, (hi.z - lo.z) / 65535.0f};
    if (!enabled || std::max({step.x, step.y, step.z}) > tolerance) {  // rounding to a step costs half of it at most
        w.u8(kRawKeys);
        for (Vec3 v : keys) w.vec3(v);
        stats.keptKeys += keys.size();
        stats.writtenBytes += w.size() - before;
        return;
    }
    auto quantize = [](float v, float lo, float step) { return step > 0.0f ? static_cast<uint16_t>(std::lround(std::clamp((v - lo) / step, 0.0f, 65535.0f))) : uint16_t{0}; };
    std::vector<std::array<uint16_t, 3>> q(keys.size());
    std::vector<Vec3> decoded(keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
        q[i] = {quantize(keys[i].x, lo.x, step.x), quantize(keys[i].y, lo.y, step.y), quantize(keys[i].z, lo.z, step.z)};
        decoded[i] = {lo.x + q[i][0] * step.x, lo.y + q[i][1] * step.y, lo.z + q[i][2] * step.z};
    }
    const std::vector<uint32_t> frames = keptFrames(keys, decoded, tolerance);
    w.u8(kReducedKeys);
    writeFrames(w, frames);
    w.vec3(lo);
    w.vec3(step);
    for (uint32_t f : frames) w.u16(q[f][0]), w.u16(q[f][1]), w.u16(q[f][2]);
    stats.keptKeys += frames.size();
    stats.writtenBytes += w.size() - before;
}

// A reduced channel's frames and keys, as they are in the file, for sampling in place.
int32_t packChannel(const std::vector<uint32_t>& frames, uint32_t frameCount, PackedKeys& packed) {
    PackedKeys::Channel c;
    c.blocks = static_cast<uint32_t>(packed.blocks.size());
    c.keys = static_cast<uint32_t>(packed.keys.size());
    packed.blocks.resize(packed.blocks.size() + (frameCount + 31) / 32);
    PackedKeys::Block* blocks = packed.blocks.data() + c.blocks;
    for (uint32_t f : frames) blocks[f / 32].kept |= 1u << (f % 32);
    uint32_t before = 0;
    for (uint32_t i = 0; i < (frameCount + 31) / 32; ++i) {
        blocks[i].before = before;
        before += static_cast<uint32_t>(std::popcount(blocks[i].kept));
    }
    packed.channels.push_back(c);
    return static_cast<int32_t>(packed.channels.size()) - 1;
}
bool validFrames(const std::vector<uint32_t>& frames, uint32_t frameCount) {
    for (size_t i = 1; i < frames.size(); ++i)
        if (frames[i] <= frames[i - 1] || frames[i] >= frameCount) return false;
    return frames.size() >= 2 && frames.back() + 1 == frameCount;
}
bool readKeyWords(Reader& r, size_t keys, PackedKeys& packed) {
    const size_t at = packed.keys.size();
    if (keys * 3 * sizeof(uint16_t) > r.remaining()) return false;
    packed.keys.resize(at + keys * 3);
    r.raw(packed.keys.data() + at, keys * 3 * sizeof(uint16_t));
    return r.ok();
}

// `packed`: keep a reduced channel compressed there (its index in `channel`) instead of a key per frame in `out`.
bool readRotations(Reader& r, uint32_t frameCount, std::vector<Quat>& out, PackedKeys* packed, int32_t& channel) {
    const uint8_t encoding = r.u8();
    if (encoding == kRawKeys) {
        out.resize(frameCount);
        r.raw(out.data(), out.size() * sizeof(Quat));
        return r.ok();
    }
    std::vector<uint32_t> frames;
    if (encoding != kReducedKeys || !readFrames(r, frameCount, frames)) return false;
    if (packed) {
        if (!validFrames(frames, frameCount)) return false;
        channel = packChannel(frames, frameCount, *packed);
        return readKeyWords(r, frames.size(), *packed);
    }
    std::vector<Quat> keys(frames.size());
    for (Quat& q : keys) {
        const uint64_t a = r.u16(), b = r.u16(), c = r.u16();
        q = unpackRotation(a | (b << 16) | (c << 32));
    }
    return r.ok() && expandKeys(frames, keys, frameCount, out);
}

bool readVectors(Reader& r, uint32_t frameCount, std::vector<Vec3>& out, PackedKeys* packed, int32_t& channel) {
    const uint8_t encoding = r.u8();
    if (encoding == kRawKeys) {
        out.resize(frameCount);
        r.raw(out.data(), out.size() * sizeof(Vec3));
        return r.ok();
    }
    std::vector<uint32_t> frames;
    if (encoding != kReducedKeys || !readFrames(r, frameCount, frames)) return false;
    const Vec3 lo = r.vec3(), step = r.vec3();
    if (packed) {
        if (!validFrames(frames, frameCount)) return false;
        channel = packChannel(frames, frameCount, *packed);
        packed->channels.back().lo = lo;
        packed->channels.back().step = step;
        return readKeyWords(r, frames.size(), *packed);
    }
    std::vector<Vec3> keys(frames.size());
    for (Vec3& v : keys) {
        const float x = r.u16(), y = r.u16(), z = r.u16();
        v = {lo.x + x * step.x, lo.y + y * step.y, lo.z + z * step.z};
    }
    return r.ok() && expandKeys(frames, keys, frameCount, out);
}

// Where a moment (frame `f.i0` and `f.a` of the way to the next) falls between a packed channel's keys: the words of
// the key before it and of the key after it, and the way between them.
struct PackedSpan {
    const uint16_t* a = nullptr;
    const uint16_t* b = nullptr;
    float t = 0.0f;
};
// (std::popcount is a call into the compiler's library where the instruction cannot be assumed)
inline uint32_t bitsSet(uint32_t v) {
    v -= (v >> 1) & 0x55555555u;
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    return (((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24;
}
inline PackedSpan packedSpan(const PackedKeys& packed, const PackedKeys::Channel& c, const ClipFrame& f) {
    const PackedKeys::Block* blocks = packed.blocks.data() + c.blocks;
    uint32_t w = f.i0 / 32;
    const uint32_t upTo = 0xFFFFFFFFu >> (31 - f.i0 % 32);  // the frames of the block up to i0
    uint32_t bits = blocks[w].kept & upTo;
    PackedSpan s;
    s.a = packed.keys.data() + c.keys + size_t{blocks[w].before + bitsSet(bits) - 1} * 3;
    s.b = s.a;
    if (f.i1 == f.i0) return s;  // the last frame: it always has a key
    uint32_t from = w;
    while (bits == 0) bits = blocks[--from].kept;  // (the first frame always has a key)
    const uint32_t f0 = from * 32 + 31 - static_cast<uint32_t>(std::countl_zero(bits));
    bits = blocks[w].kept & ~upTo;
    while (bits == 0) bits = blocks[++w].kept;  // (and so has the last one)
    const uint32_t f1 = w * 32 + static_cast<uint32_t>(std::countr_zero(bits));
    s.b = s.a + 3;
    s.t = (static_cast<float>(f.i0 - f0) + f.a) / static_cast<float>(f1 - f0);
    return s;
}
Quat packedRotation(const PackedKeys& packed, int32_t channel, const ClipFrame& f) {
    const PackedSpan s = packedSpan(packed, packed.channels[static_cast<size_t>(channel)], f);
    auto bits = [](const uint16_t* w) { return w[0] | (uint64_t{w[1]} << 16) | (uint64_t{w[2]} << 32); };
    return s.t > 0.0f ? blendPacked(bits(s.a), bits(s.b), s.t) : unpackRotation(bits(s.a));
}
Vec3 packedVector(const PackedKeys& packed, int32_t channel, const ClipFrame& f) {
    const PackedKeys::Channel& c = packed.channels[static_cast<size_t>(channel)];
    const PackedSpan s = packedSpan(packed, c, f);
    // (blended before scaling: the range is the same for both keys)
    auto axis = [&](int i, float lo, float step) {
        const float a = s.a[i], b = s.b[i];
        return lo + (a + (b - a) * s.t) * step;
    };
    return {axis(0, c.lo.x, c.step.x), axis(1, c.lo.y, c.step.y), axis(2, c.lo.z, c.step.z)};
}

// The channels a track has, at a moment, into a bone's transform (the others stay as they are).
void sampleTrack(const AnimationClip& clip, const AnimationTrack& tr, const ClipFrame& f, BoneTransform& out) {
    if (tr.packedTranslations >= 0) out.translation = packedVector(clip.packed, tr.packedTranslations, f);
    else if (!tr.translations.empty()) out.translation = lerp(key(tr.translations, f.i0), key(tr.translations, f.i1), f.a);
    if (tr.packedRotations >= 0) out.rotation = packedRotation(clip.packed, tr.packedRotations, f);
    else if (!tr.rotations.empty()) out.rotation = nlerp(key(tr.rotations, f.i0), key(tr.rotations, f.i1), f.a);
    if (tr.packedScales >= 0) out.scale = packedVector(clip.packed, tr.packedScales, f);
    else if (!tr.scales.empty()) out.scale = lerp(key(tr.scales, f.i0), key(tr.scales, f.i1), f.a);
}
}  // namespace

const char* propertyTypeName(PropertyType t) { return kTypeNames[static_cast<size_t>(t)]; }
bool propertyTypeFrom(std::string_view name, PropertyType& out) {
    for (size_t i = 0; i < std::size(kTypeNames); ++i)
        if (name == kTypeNames[i]) {
            out = static_cast<PropertyType>(i);
            return true;
        }
    return false;
}
const char* trackSideName(TrackSide s) { return kSideNames[static_cast<size_t>(s)]; }
TrackSide trackSideFrom(std::string_view name) {
    for (size_t i = 0; i < std::size(kSideNames); ++i)
        if (name == kSideNames[i]) return static_cast<TrackSide>(i);
    return TrackSide::Auto;
}

const AnimationClip* AnimationClipSet::find(std::string_view name) const {
    const uint32_t h = nameHash(name);
    for (const AnimationClip& c : clips)
        if (c.nameHash == h) return &c;
    return nullptr;
}

bool writeClips(const std::filesystem::path& path, const AnimationClipSet& set, std::string* error, const ClipCompression& compression,
                ClipCompressionStats* statsOut) {
    ClipCompressionStats stats;
    auto fail = [&](const AnimationClip& c, const std::string& what) {
        if (error) *error = "clip '" + c.name + "': " + what;
        return false;
    };
    Writer w;
    w.u32(kMagic);
    w.u32(kClipFileVersion);
    w.u32(static_cast<uint32_t>(set.clips.size()));
    std::vector<size_t> boneOffsetAt, propertyOffsetAt;
    for (const AnimationClip& c : set.clips) {
        w.str(c.name);
        w.f32(c.duration);
        w.f32(c.sampleRate);
        w.u32(c.frameCount);
        w.u32(c.flags);
        w.vec3(c.rootVelocity);
        w.u32(static_cast<uint32_t>(c.tracks.size()));
        boneOffsetAt.push_back(w.size());
        w.u64(0);  // where its bone keys start (patched below)
        w.f32(c.eventWeight);
        w.u32(static_cast<uint32_t>(c.events.size()));
        for (const ClipEvent& e : c.events) {
            w.f32(e.time);
            w.str(e.name);
            w.u8(e.server ? 1 : 0);
            w.f32(e.value);
            w.str(e.text);
        }
        w.u32(static_cast<uint32_t>(c.markers.size()));
        for (const ClipMarker& m : c.markers) {
            w.f32(m.time);
            w.str(m.name);
        }
        w.u32(static_cast<uint32_t>(c.properties.size()));
        for (const PropertyTrack& p : c.properties) {
            w.u64(p.target);
            w.str(p.label);
            w.str(p.component);
            w.str(p.field);
            w.u8(static_cast<uint8_t>(p.axis));
            w.u8(static_cast<uint8_t>(p.side));
            w.u8(static_cast<uint8_t>(p.type));
        }
        propertyOffsetAt.push_back(w.size());
        w.u64(0);  // where its property keys start
        w.str(c.regionPreset);
        w.u32(static_cast<uint32_t>(c.regionBones.size()));
        for (const std::string& b : c.regionBones) w.str(b);
        w.u32(static_cast<uint32_t>(c.regionExclude.size()));
        for (const std::string& b : c.regionExclude) w.str(b);
        w.u32(static_cast<uint32_t>(c.entries.size()));
        for (const ClipEntry& e : c.entries) {
            w.u64(e.from);
            w.u32(e.fromClip);
            w.f32(e.duration);
            w.u32(static_cast<uint32_t>(e.bones.size()));
            for (const ClipEntry::Bone& b : e.bones) {
                w.str(b.name);
                w.vec3(b.translation);
                w.f32(b.rotation.x), w.f32(b.rotation.y), w.f32(b.rotation.z), w.f32(b.rotation.w);
            }
        }
    }
    // property keys: what the server reads
    for (size_t i = 0; i < set.clips.size(); ++i) {
        w.patchU64(propertyOffsetAt[i], w.size());
        const AnimationClip& c = set.clips[i];
        for (const PropertyTrack& p : c.properties) {
            if (steppedType(p.type)) {
                if (p.stepTimes.size() != p.stepValues.size() || p.stepTimes.empty()) return fail(c, "property '" + p.field + "' has no keys");
                w.u32(static_cast<uint32_t>(p.stepTimes.size()));
                for (size_t k = 0; k < p.stepTimes.size(); ++k) {
                    w.f32(p.stepTimes[k]);
                    w.u64(p.stepValues[k]);
                }
            } else {
                const uint32_t n = floatsOf(p.type);
                const bool constant = p.samples.size() == n;
                if (!constant && p.samples.size() != size_t{n} * c.frameCount) return fail(c, "property '" + p.field + "' has a wrong number of samples");
                w.u8(constant ? 1 : 0);
                w.raw(p.samples.data(), p.samples.size() * sizeof(float));
            }
        }
    }
    // bone keys: clients and the editor
    for (size_t i = 0; i < set.clips.size(); ++i) {
        w.patchU64(boneOffsetAt[i], w.size());
        const AnimationClip& c = set.clips[i];
        for (const AnimationTrack& t : c.tracks) {
            if (!channelSizeOk(t.translations.size(), c.frameCount) || !channelSizeOk(t.rotations.size(), c.frameCount) ||
                !channelSizeOk(t.scales.size(), c.frameCount))
                return fail(c, "track '" + t.bone + "' has a wrong number of keys");
            const bool at = t.translations.size() > 1, ar = t.rotations.size() > 1, as = t.scales.size() > 1;
            w.str(t.bone);
            w.u8(static_cast<uint8_t>((at ? kAnimatedT : 0) | (ar ? kAnimatedR : 0) | (as ? kAnimatedS : 0) | (t.translations.empty() ? kAbsentT : 0) |
                                      (t.rotations.empty() ? kAbsentR : 0) | (t.scales.empty() ? kAbsentS : 0)));
            // a constant channel is its one key; an animated one is compressed (or raw floats, ClipCompression::off)
            if (at) writeVectors(w, t.translations, compression.enabled, compression.translation, stats);
            else for (Vec3 v : t.translations) w.vec3(v);
            if (ar) writeRotations(w, t.rotations, compression, stats);
            else for (Quat q : t.rotations) w.quat(q);
            if (as) writeVectors(w, t.scales, compression.enabled, compression.scale, stats);
            else for (Vec3 v : t.scales) w.vec3(v);
        }
    }
    if (statsOut) *statsOut = stats;
    return w.save(path, error);
}

uint32_t clipFileVersion(const std::filesystem::path& path) {
    Reader r;
    if (!r.load(path, nullptr, 8)) return 0;
    const uint32_t magic = r.u32(), version = r.u32();
    return r.ok() && magic == kMagic ? version : 0;
}

bool readClips(const std::filesystem::path& path, AnimationClipSet& set, ClipLoad load, std::string* error) {
    Reader r;
    if (!r.load(path, error)) return false;
    set = AnimationClipSet{};
    uint32_t count = 0;
    const uint32_t magic = r.u32(), version = r.u32();
    if (magic != kMagic || version < 1 || version > kClipFileVersion || !r.u32(count) || count > 65535) return r.fail("not a valid .anim file: ", path, error);
    std::vector<uint64_t> boneOffsets(count), propertyOffsets(count, 0);
    std::vector<uint32_t> trackCounts(count);
    set.clips.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        AnimationClip& c = set.clips[i];
        c.name = r.str();
        c.nameHash = nameHash(c.name);
        c.duration = r.f32();
        c.sampleRate = r.f32();
        c.frameCount = r.u32();
        c.flags = r.u32();
        if (version >= 2) c.rootVelocity = r.vec3();
        trackCounts[i] = r.u32();
        boneOffsets[i] = r.u64();
        if (version >= 3) {
            c.eventWeight = r.f32();
            const uint32_t events = r.u32();
            if (!r.ok() || events > 65535) return r.fail("not a valid .anim file: ", path, error);
            c.events.resize(events);
            for (ClipEvent& e : c.events) {
                e.time = r.f32();
                e.name = r.str();
                e.nameHash = nameHash(e.name);
                e.server = r.u8() != 0;
                e.value = r.f32();
                e.text = r.str();
            }
            const uint32_t markers = r.u32();
            if (!r.ok() || markers > 65535) return r.fail("not a valid .anim file: ", path, error);
            c.markers.resize(markers);
            for (ClipMarker& m : c.markers) {
                m.time = r.f32();
                m.name = r.str();
                m.nameHash = nameHash(m.name);
            }
            const uint32_t properties = r.u32();
            if (!r.ok() || properties > 65535) return r.fail("not a valid .anim file: ", path, error);
            c.properties.resize(properties);
            for (PropertyTrack& p : c.properties) {
                p.target = r.u64();
                p.label = r.str();
                p.component = r.str();
                p.field = r.str();
                p.axis = static_cast<int8_t>(r.u8());
                p.side = static_cast<TrackSide>(std::min<uint8_t>(r.u8(), 3));
                const uint8_t type = r.u8();
                if (type > static_cast<uint8_t>(PropertyType::Asset)) return r.fail("unknown property type in ", path, error);
                p.type = static_cast<PropertyType>(type);
            }
            propertyOffsets[i] = r.u64();
        }
        if (version >= 4) {
            c.regionPreset = r.str();
            for (std::vector<std::string>* list : {&c.regionBones, &c.regionExclude}) {
                const uint32_t n = r.u32();
                if (!r.ok() || n > 65535) return r.fail("not a valid .anim file: ", path, error);
                list->resize(n);
                for (std::string& b : *list) b = r.str();
            }
        }
        if (version >= 5) {
            const uint32_t entries = r.u32();
            if (!r.ok() || entries > 1024) return r.fail("not a valid .anim file: ", path, error);
            c.entries.resize(entries);
            for (ClipEntry& e : c.entries) {
                e.from = r.u64();
                e.fromClip = r.u32();
                e.duration = r.f32();
                const uint32_t bones = r.u32();
                if (!r.ok() || bones > 65535) return r.fail("not a valid .anim file: ", path, error);
                e.bones.resize(bones);
                for (ClipEntry::Bone& b : e.bones) {
                    b.name = r.str();
                    b.hash = nameHash(b.name);
                    b.translation = r.vec3();
                    b.rotation.x = r.f32(), b.rotation.y = r.f32(), b.rotation.z = r.f32(), b.rotation.w = r.f32();
                }
            }
        }
        if (!r.ok() || c.frameCount == 0 || c.frameCount > kMaxFrames || trackCounts[i] > 65535 || !(c.sampleRate > 0))
            return r.fail("not a valid .anim file: ", path, error);
    }
    if (load == ClipLoad::Metadata) return true;
    for (uint32_t i = 0; i < count && version >= 3; ++i) {
        AnimationClip& c = set.clips[i];
        r.seek(static_cast<size_t>(propertyOffsets[i]));
        for (PropertyTrack& p : c.properties) {
            if (steppedType(p.type)) {
                const uint32_t n = r.u32();
                if (!r.ok() || n == 0 || n > kMaxFrames) return r.fail("truncated .anim file: ", path, error);
                p.stepTimes.resize(n);
                p.stepValues.resize(n);
                for (uint32_t k = 0; k < n; ++k) {
                    p.stepTimes[k] = r.f32();
                    p.stepValues[k] = r.u64();
                }
            } else {
                const bool constant = r.u8() != 0;
                p.samples.resize(size_t{floatsOf(p.type)} * (constant ? 1 : c.frameCount));
                r.raw(p.samples.data(), p.samples.size() * sizeof(float));
            }
            if (!r.ok()) return r.fail("truncated .anim file: ", path, error);
        }
    }
    if (load == ClipLoad::Properties) return true;
    for (uint32_t i = 0; i < count; ++i) {
        AnimationClip& c = set.clips[i];
        r.seek(static_cast<size_t>(boneOffsets[i]));
        c.tracks.resize(trackCounts[i]);
        PackedKeys* packed = load == ClipLoad::Sampling ? &c.packed : nullptr;
        for (AnimationTrack& t : c.tracks) {
            t.bone = r.str();
            t.boneHash = nameHash(t.bone);
            const uint8_t bits = r.u8();
            if (!r.ok()) break;
            const uint32_t animated = version >= 6 ? 0 : c.frameCount;  // (version 6: sized by how it is stored)
            t.translations.resize((bits & kAbsentT) ? 0 : (bits & kAnimatedT) ? animated : 1);
            t.rotations.resize((bits & kAbsentR) ? 0 : (bits & kAnimatedR) ? animated : 1);
            t.scales.resize((bits & kAbsentS) ? 0 : (bits & kAnimatedS) ? animated : 1);
            if (version >= 6) {  // animated channels say how they are stored
                bool ok = (bits & kAnimatedT) ? readVectors(r, c.frameCount, t.translations, packed, t.packedTranslations) : (r.raw(t.translations.data(), t.translations.size() * sizeof(Vec3)), r.ok());
                ok = ok && ((bits & kAnimatedR) ? readRotations(r, c.frameCount, t.rotations, packed, t.packedRotations) : (r.raw(t.rotations.data(), t.rotations.size() * sizeof(Quat)), r.ok()));
                ok = ok && ((bits & kAnimatedS) ? readVectors(r, c.frameCount, t.scales, packed, t.packedScales) : (r.raw(t.scales.data(), t.scales.size() * sizeof(Vec3)), r.ok()));
                if (!ok) return r.fail("broken bone keys in .anim file: ", path, error);
                continue;
            }
            r.raw(t.translations.data(), t.translations.size() * sizeof(Vec3));
            r.raw(t.rotations.data(), t.rotations.size() * sizeof(Quat));
            r.raw(t.scales.data(), t.scales.size() * sizeof(Vec3));
        }
        if (!r.ok()) return r.fail("truncated .anim file: ", path, error);
        c.packed.channels.shrink_to_fit(), c.packed.blocks.shrink_to_fit(), c.packed.keys.shrink_to_fit();  // kept as long as the clip
    }
    return true;
}

std::vector<int> mapTracks(const AnimationClip& clip, const Skeleton& skeleton) {
    std::vector<int> map(clip.tracks.size(), -1);
    for (size_t i = 0; i < clip.tracks.size(); ++i) map[i] = skeleton.findHash(clip.tracks[i].boneHash);
    return map;
}

ClipFrame clipFrame(const AnimationClip& clip, float time, bool loop) {
    ClipFrame f;
    float t = time;
    if (clip.duration > 0.0f) {
        if (loop) {
            if (t < 0.0f || t >= clip.duration) {
                t -= std::floor(t / clip.duration) * clip.duration;
                if (t >= clip.duration) t = 0.0f;  // rounding at the very end
            }
        } else {
            t = std::clamp(t, 0.0f, clip.duration);
        }
    } else {
        t = 0.0f;
    }
    f.time = t;
    if (clip.frameCount == 0) return f;
    const float x = t * clip.sampleRate;
    uint32_t i0 = static_cast<uint32_t>(x);
    if (i0 >= clip.frameCount) i0 = clip.frameCount - 1;
    f.i0 = i0;
    f.i1 = std::min(i0 + 1, clip.frameCount - 1);
    f.a = std::clamp(x - static_cast<float>(i0), 0.0f, 1.0f);
    return f;
}

void sampleClipOver(const AnimationClip& clip, const std::vector<int>& trackToBone, float time, bool loop, std::vector<BoneTransform>& pose) {
    if (clip.frameCount == 0) return;
    const ClipFrame f = clipFrame(clip, time, loop);
    const size_t tracks = std::min(clip.tracks.size(), trackToBone.size());
    for (size_t k = 0; k < tracks; ++k) {
        const int bone = trackToBone[k];
        if (bone < 0 || static_cast<size_t>(bone) >= pose.size()) continue;
        sampleTrack(clip, clip.tracks[k], f, pose[static_cast<size_t>(bone)]);
    }
}

BoneTransform addPose(const BoneTransform& base, const BoneTransform& d, float w) {
    BoneTransform out;
    // the part `w` of the change: nlerp from no turn (the change is small, as the shorter way round)
    Quat part = d.rotation;
    if (w < 1.0f) {
        const float s = part.w < 0.0f ? -1.0f : 1.0f;
        part = normalize(Quat{part.x * s * w, part.y * s * w, part.z * s * w, 1.0f + (part.w * s - 1.0f) * w});
    }
    out.rotation = base.rotation * part;  // unit times unit: no normalizing needed (the pose is new every frame)
    out.translation = base.translation + d.translation * w;
    out.scale = {base.scale.x * (1.0f + (d.scale.x - 1.0f) * w), base.scale.y * (1.0f + (d.scale.y - 1.0f) * w), base.scale.z * (1.0f + (d.scale.z - 1.0f) * w)};
    return out;
}

BoneTransform poseDelta(const BoneTransform& r, const BoneTransform& p) {
    BoneTransform d;
    d.rotation = normalize(conjugate(r.rotation) * p.rotation);
    d.translation = p.translation - r.translation;
    d.scale = {r.scale.x != 0 ? p.scale.x / r.scale.x : 1.0f, r.scale.y != 0 ? p.scale.y / r.scale.y : 1.0f, r.scale.z != 0 ? p.scale.z / r.scale.z : 1.0f};
    return d;
}

void sampleClip(const AnimationClip& clip, const std::vector<int>& trackToBone, const Skeleton& skeleton, float time, bool loop,
                std::vector<BoneTransform>& pose, bool asDelta) {
    const size_t n = skeleton.bones.size();
    pose.resize(n);
    const bool additive = (clip.flags & kClipAdditive) != 0;
    if (additive) {
        for (size_t i = 0; i < n; ++i) pose[i] = BoneTransform{};  // no change
    } else {
        for (size_t i = 0; i < n; ++i) pose[i] = skeleton.bones[i].rest;
    }
    if (clip.frameCount == 0) return;
    const ClipFrame f = clipFrame(clip, time, loop);
    const size_t tracks = std::min(clip.tracks.size(), trackToBone.size());
    for (size_t k = 0; k < tracks; ++k) {
        const int bone = trackToBone[k];
        if (bone < 0 || static_cast<size_t>(bone) >= n) continue;
        sampleTrack(clip, clip.tracks[k], f, pose[static_cast<size_t>(bone)]);
    }
    if (additive && !asDelta)  // shown on its own: on the rest pose
        for (size_t i = 0; i < n; ++i) pose[i] = addPose(skeleton.bones[i].rest, pose[i], 1.0f);
}

void sampleProperty(const PropertyTrack& track, const ClipFrame& f, float* out) {
    const uint32_t n = floatsOf(track.type);
    if (track.samples.size() <= n) {  // constant (or empty: zeros)
        for (uint32_t c = 0; c < n; ++c) out[c] = c < track.samples.size() ? track.samples[c] : 0.0f;
        if (track.type == PropertyType::Quat && track.samples.size() < 4) out[3] = 1.0f;
        return;
    }
    const float* a = track.samples.data() + size_t{f.i0} * n;
    const float* b = track.samples.data() + size_t{f.i1} * n;
    if (track.type == PropertyType::Quat) {
        const Quat q = nlerp(Quat{a[0], a[1], a[2], a[3]}, Quat{b[0], b[1], b[2], b[3]}, f.a);
        out[0] = q.x, out[1] = q.y, out[2] = q.z, out[3] = q.w;
        return;
    }
    for (uint32_t c = 0; c < n; ++c) out[c] = a[c] + (b[c] - a[c]) * f.a;
}

uint64_t sampleStepped(const PropertyTrack& track, float time) {
    if (track.stepValues.empty()) return 0;
    // keys are few: a linear scan from the end is as fast as a binary search
    size_t k = track.stepTimes.size();
    while (k > 1 && track.stepTimes[k - 1] > time) --k;
    return track.stepValues[k - 1];
}

void localToModel(const Skeleton& skeleton, const std::vector<BoneTransform>& local, std::vector<Mat34>& model) {
    const size_t n = skeleton.bones.size();
    model.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const Mat34 m = toMatrix(i < local.size() ? local[i] : skeleton.bones[i].rest);
        const int p = skeleton.bones[i].parent;
        model[i] = p >= 0 ? model[static_cast<size_t>(p)] * m : m;
    }
}

bool posedBounds(const Skeleton& skeleton, const std::vector<Mat34>& model, Vec3& mn, Vec3& mx) {
    constexpr float inf = std::numeric_limits<float>::infinity();
    mn = {inf, inf, inf};
    mx = {-inf, -inf, -inf};
    bool any = false;
    for (size_t i = 0; i < skeleton.bones.size() && i < model.size(); ++i) {
        const Bone& b = skeleton.bones[i];
        if (!b.hasBounds()) continue;
        // the box's center and half extents, moved by the bone's matrix (|M| * extents)
        const Vec3 c = (b.boundsMin + b.boundsMax) * 0.5f, e = (b.boundsMax - b.boundsMin) * 0.5f;
        const Mat34& m = model[i];
        const Vec3 pc = m.point(c);
        const Vec3 pe{std::fabs(m.m[0][0]) * e.x + std::fabs(m.m[0][1]) * e.y + std::fabs(m.m[0][2]) * e.z,
                      std::fabs(m.m[1][0]) * e.x + std::fabs(m.m[1][1]) * e.y + std::fabs(m.m[1][2]) * e.z,
                      std::fabs(m.m[2][0]) * e.x + std::fabs(m.m[2][1]) * e.y + std::fabs(m.m[2][2]) * e.z};
        mn = {std::min(mn.x, pc.x - pe.x), std::min(mn.y, pc.y - pe.y), std::min(mn.z, pc.z - pe.z)};
        mx = {std::max(mx.x, pc.x + pe.x), std::max(mx.y, pc.y + pe.y), std::max(mx.z, pc.z + pe.z)};
        any = true;
    }
    if (!any) mn = mx = Vec3{};
    return any;
}

}  // namespace me::anim

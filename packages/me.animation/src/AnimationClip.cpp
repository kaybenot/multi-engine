#include "me/animation/AnimationClip.h"

#include <algorithm>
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

bool writeClips(const std::filesystem::path& path, const AnimationClipSet& set, std::string* error) {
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
            for (Vec3 v : t.translations) w.vec3(v);
            for (Quat q : t.rotations) w.quat(q);
            for (Vec3 v : t.scales) w.vec3(v);
        }
    }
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
        for (AnimationTrack& t : c.tracks) {
            t.bone = r.str();
            t.boneHash = nameHash(t.bone);
            const uint8_t bits = r.u8();
            if (!r.ok()) break;
            t.translations.resize((bits & kAbsentT) ? 0 : (bits & kAnimatedT) ? c.frameCount : 1);
            t.rotations.resize((bits & kAbsentR) ? 0 : (bits & kAnimatedR) ? c.frameCount : 1);
            t.scales.resize((bits & kAbsentS) ? 0 : (bits & kAnimatedS) ? c.frameCount : 1);
            r.raw(t.translations.data(), t.translations.size() * sizeof(Vec3));
            r.raw(t.rotations.data(), t.rotations.size() * sizeof(Quat));
            r.raw(t.scales.data(), t.scales.size() * sizeof(Vec3));
        }
        if (!r.ok()) return r.fail("truncated .anim file: ", path, error);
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
        const AnimationTrack& tr = clip.tracks[k];
        BoneTransform& out = pose[static_cast<size_t>(bone)];
        if (!tr.translations.empty()) out.translation = lerp(key(tr.translations, f.i0), key(tr.translations, f.i1), f.a);
        if (!tr.rotations.empty()) out.rotation = nlerp(key(tr.rotations, f.i0), key(tr.rotations, f.i1), f.a);
        if (!tr.scales.empty()) out.scale = lerp(key(tr.scales, f.i0), key(tr.scales, f.i1), f.a);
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
    const uint32_t i0 = f.i0, i1 = f.i1;
    const float a = f.a;

    const size_t tracks = std::min(clip.tracks.size(), trackToBone.size());
    for (size_t k = 0; k < tracks; ++k) {
        const int bone = trackToBone[k];
        if (bone < 0 || static_cast<size_t>(bone) >= n) continue;
        const AnimationTrack& tr = clip.tracks[k];
        BoneTransform& out = pose[static_cast<size_t>(bone)];
        if (!tr.translations.empty()) out.translation = lerp(key(tr.translations, i0), key(tr.translations, i1), a);
        if (!tr.rotations.empty()) out.rotation = nlerp(key(tr.rotations, i0), key(tr.rotations, i1), a);
        if (!tr.scales.empty()) out.scale = lerp(key(tr.scales, i0), key(tr.scales, i1), a);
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

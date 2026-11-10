#include "me/animation/AnimationClip.h"

#include <limits>

#include "BinaryIO.h"

namespace me::anim {

namespace {
constexpr uint32_t kMagic = 0x4E41454D;  // "MEAN"
constexpr uint32_t kMaxFrames = 1u << 20;

enum TrackBits : uint8_t { kAnimatedT = 1, kAnimatedR = 2, kAnimatedS = 4 };

// Key i of a channel that has either one key or one per frame.
template <class T>
const T& key(const std::vector<T>& keys, uint32_t i) {
    return keys.size() == 1 ? keys[0] : keys[i];
}
}  // namespace

const AnimationClip* AnimationClipSet::find(std::string_view name) const {
    const uint32_t h = nameHash(name);
    for (const AnimationClip& c : clips)
        if (c.nameHash == h) return &c;
    return nullptr;
}

bool writeClips(const std::filesystem::path& path, const AnimationClipSet& set, std::string* error) {
    Writer w;
    w.u32(kMagic);
    w.u32(kClipFileVersion);
    w.u32(static_cast<uint32_t>(set.clips.size()));
    std::vector<size_t> offsetAt;
    for (const AnimationClip& c : set.clips) {
        w.str(c.name);
        w.f32(c.duration);
        w.f32(c.sampleRate);
        w.u32(c.frameCount);
        w.u32(c.flags);
        w.vec3(c.rootVelocity);
        w.u32(static_cast<uint32_t>(c.tracks.size()));
        offsetAt.push_back(w.size());
        w.u64(0);  // where its keys start (patched below)
    }
    for (size_t i = 0; i < set.clips.size(); ++i) {
        w.patchU64(offsetAt[i], w.size());
        const AnimationClip& c = set.clips[i];
        for (const AnimationTrack& t : c.tracks) {
            const bool at = t.translations.size() > 1, ar = t.rotations.size() > 1, as = t.scales.size() > 1;
            if ((at && t.translations.size() != c.frameCount) || (ar && t.rotations.size() != c.frameCount) ||
                (as && t.scales.size() != c.frameCount) || t.translations.empty() || t.rotations.empty() || t.scales.empty()) {
                if (error) *error = "clip '" + c.name + "': track '" + t.bone + "' has a wrong number of keys";
                return false;
            }
            w.str(t.bone);
            w.u8(static_cast<uint8_t>((at ? kAnimatedT : 0) | (ar ? kAnimatedR : 0) | (as ? kAnimatedS : 0)));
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

bool readClips(const std::filesystem::path& path, AnimationClipSet& set, bool metadataOnly, std::string* error) {
    Reader r;
    if (!r.load(path, error)) return false;
    set = AnimationClipSet{};
    uint32_t count = 0;
    const uint32_t magic = r.u32(), version = r.u32();
    if (magic != kMagic || version < 1 || version > kClipFileVersion || !r.u32(count) || count > 65535) return r.fail("not a valid .anim file: ", path, error);
    std::vector<uint64_t> offsets(count);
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
        offsets[i] = r.u64();
        if (!r.ok() || c.frameCount == 0 || c.frameCount > kMaxFrames || trackCounts[i] > 65535 || !(c.sampleRate > 0))
            return r.fail("not a valid .anim file: ", path, error);
    }
    if (metadataOnly) return true;
    for (uint32_t i = 0; i < count; ++i) {
        AnimationClip& c = set.clips[i];
        r.seek(static_cast<size_t>(offsets[i]));
        c.tracks.resize(trackCounts[i]);
        for (AnimationTrack& t : c.tracks) {
            t.bone = r.str();
            t.boneHash = nameHash(t.bone);
            const uint8_t bits = r.u8();
            if (!r.ok()) break;
            t.translations.resize((bits & kAnimatedT) ? c.frameCount : 1);
            t.rotations.resize((bits & kAnimatedR) ? c.frameCount : 1);
            t.scales.resize((bits & kAnimatedS) ? c.frameCount : 1);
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

void sampleClip(const AnimationClip& clip, const std::vector<int>& trackToBone, const Skeleton& skeleton, float time, bool loop,
                std::vector<BoneTransform>& pose) {
    const size_t n = skeleton.bones.size();
    pose.resize(n);
    for (size_t i = 0; i < n; ++i) pose[i] = skeleton.bones[i].rest;
    if (clip.frameCount == 0) return;

    float t = time;
    if (clip.duration > 0.0f) {
        if (loop) {
            t = std::fmod(t, clip.duration);
            if (t < 0.0f) t += clip.duration;
        } else {
            t = std::clamp(t, 0.0f, clip.duration);
        }
    } else {
        t = 0.0f;
    }
    const float f = t * clip.sampleRate;
    uint32_t i0 = static_cast<uint32_t>(f);
    if (i0 >= clip.frameCount) i0 = clip.frameCount - 1;
    const uint32_t i1 = std::min(i0 + 1, clip.frameCount - 1);
    const float a = std::clamp(f - static_cast<float>(i0), 0.0f, 1.0f);

    const size_t tracks = std::min(clip.tracks.size(), trackToBone.size());
    for (size_t k = 0; k < tracks; ++k) {
        const int bone = trackToBone[k];
        if (bone < 0 || static_cast<size_t>(bone) >= n) continue;
        const AnimationTrack& tr = clip.tracks[k];
        if (tr.translations.empty() || tr.rotations.empty() || tr.scales.empty()) continue;
        BoneTransform& out = pose[static_cast<size_t>(bone)];
        out.translation = lerp(key(tr.translations, i0), key(tr.translations, i1), a);
        out.rotation = nlerp(key(tr.rotations, i0), key(tr.rotations, i1), a);
        out.scale = lerp(key(tr.scales, i0), key(tr.scales, i1), a);
    }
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

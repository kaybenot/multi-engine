#include "me/animation/Skeleton.h"

#include "BinaryIO.h"

namespace me::anim {

namespace {
constexpr uint32_t kMagic = 0x4B53454D;  // "MESK"

void writeLimit(Writer& w, const JointLimit& l) {
    w.u8(static_cast<uint8_t>(l.type));
    w.vec3(l.axis);
    w.f32(l.minAngle);
    w.f32(l.maxAngle);
    w.f32(l.swing[0]);
    w.f32(l.swing[1]);
    w.f32(l.twistMin);
    w.f32(l.twistMax);
    uint8_t locks = 0;
    for (int i = 0; i < 3; ++i) locks |= static_cast<uint8_t>((l.lockRotation[i] ? 1u : 0u) << i | (l.lockTranslation[i] ? 1u : 0u) << (i + 3));
    w.u8(locks);
    w.f32(l.stiffness);
}

JointLimit readLimit(Reader& r) {
    JointLimit l;
    const uint8_t type = r.u8();
    l.type = type <= static_cast<uint8_t>(JointType::Ball) ? static_cast<JointType>(type) : JointType::Free;
    l.axis = r.vec3();
    l.minAngle = r.f32();
    l.maxAngle = r.f32();
    l.swing[0] = r.f32();
    l.swing[1] = r.f32();
    l.twistMin = r.f32();
    l.twistMax = r.f32();
    const uint8_t locks = r.u8();
    for (int i = 0; i < 3; ++i) {
        l.lockRotation[i] = (locks >> i) & 1u;
        l.lockTranslation[i] = (locks >> (i + 3)) & 1u;
    }
    l.stiffness = r.f32();
    return l;
}
}  // namespace

bool Skeleton::hasHumanoid() const {
    for (int32_t b : humanoid)
        if (b >= 0) return true;
    return false;
}

int Skeleton::find(std::string_view name) const { return findHash(nameHash(name)); }

int Skeleton::findHash(uint32_t hash) const {
    for (size_t i = 0; i < bones.size(); ++i)
        if (bones[i].nameHash == hash) return static_cast<int>(i);
    return -1;
}

bool writeSkeleton(const std::filesystem::path& path, const Skeleton& skeleton, std::string* error) {
    Writer w;
    w.u32(kMagic);
    w.u32(kSkeletonFileVersion);
    w.u32(static_cast<uint32_t>(skeleton.bones.size()));
    for (const Bone& b : skeleton.bones) {
        w.str(b.name);
        w.i32(b.parent);
        w.transform(b.rest);
        w.raw(&b.inverseBind, sizeof(Mat34));
        w.vec3(b.boundsMin);
        w.vec3(b.boundsMax);
    }
    // version 2: the profile, chains, limits (only bones that have one)
    w.u8(skeleton.hasHumanoid() ? 1 : 0);
    if (skeleton.hasHumanoid())
        for (int32_t b : skeleton.humanoid) w.i32(b);
    w.u32(static_cast<uint32_t>(skeleton.chains.size()));
    for (const BoneChainDef& c : skeleton.chains) {
        w.str(c.name);
        w.str(c.start);
        w.str(c.end);
    }
    uint32_t limited = 0;
    for (size_t i = 0; i < skeleton.limits.size() && i < skeleton.bones.size(); ++i) limited += skeleton.limits[i].any() ? 1 : 0;
    w.u32(limited);
    for (size_t i = 0; i < skeleton.limits.size() && i < skeleton.bones.size(); ++i)
        if (skeleton.limits[i].any()) {
            w.u32(static_cast<uint32_t>(i));
            writeLimit(w, skeleton.limits[i]);
        }
    return w.save(path, error);
}

bool readSkeleton(const std::filesystem::path& path, Skeleton& skeleton, std::string* error) {
    Reader r;
    if (!r.load(path, error)) return false;
    skeleton = Skeleton{};
    uint32_t count = 0;
    const bool magic = r.u32() == kMagic;
    const uint32_t version = r.u32();
    if (!magic || version < 1 || version > kSkeletonFileVersion || !r.u32(count) || count > 65535) return r.fail("not a valid .skel file: ", path, error);
    skeleton.bones.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        Bone& b = skeleton.bones[i];
        b.name = r.str();
        b.nameHash = nameHash(b.name);
        b.parent = r.i32();
        b.rest = r.transform();
        r.raw(&b.inverseBind, sizeof(Mat34));
        b.boundsMin = r.vec3();
        b.boundsMax = r.vec3();
        if (b.parent >= static_cast<int32_t>(i) || b.parent < -1) return r.fail("bad bone order in ", path, error);
    }
    if (version >= 2) {
        if (r.u8()) {
            for (int32_t& b : skeleton.humanoid) {
                b = r.i32();
                if (b < -1 || b >= static_cast<int32_t>(count)) b = -1;
            }
        }
        const uint32_t chains = r.u32();
        if (chains > 4096) return r.fail("bad chain count in ", path, error);
        for (uint32_t i = 0; i < chains && r.ok(); ++i) {
            BoneChainDef c;
            c.name = r.str();
            c.start = r.str();
            c.end = r.str();
            skeleton.chains.push_back(std::move(c));
        }
        const uint32_t limited = r.u32();
        if (limited > count) return r.fail("bad joint limit count in ", path, error);
        if (limited) skeleton.limits.resize(count);
        for (uint32_t i = 0; i < limited && r.ok(); ++i) {
            const uint32_t bone = r.u32();
            const JointLimit l = readLimit(r);
            if (bone < count) skeleton.limits[bone] = l;
        }
    }
    if (!r.ok()) return r.fail("truncated .skel file: ", path, error);
    return true;
}

}  // namespace me::anim

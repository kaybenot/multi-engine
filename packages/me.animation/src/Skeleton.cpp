#include "me/animation/Skeleton.h"

#include "BinaryIO.h"

namespace me::anim {

namespace {
constexpr uint32_t kMagic = 0x4B53454D;  // "MESK"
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
    return w.save(path, error);
}

bool readSkeleton(const std::filesystem::path& path, Skeleton& skeleton, std::string* error) {
    Reader r;
    if (!r.load(path, error)) return false;
    skeleton = Skeleton{};
    uint32_t count = 0;
    if (r.u32() != kMagic || r.u32() != kSkeletonFileVersion || !r.u32(count) || count > 65535) return r.fail("not a valid .skel file: ", path, error);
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
    if (!r.ok()) return r.fail("truncated .skel file: ", path, error);
    return true;
}

}  // namespace me::anim

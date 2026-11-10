// Animation tests (no GPU): pose math, .skel / .anim / .mesh (skin) files, clip sampling, bounds.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <utility>

#include <nlohmann/json.hpp>

#include "me/animation/AnimationClip.h"
#include "me/animation/BlendTree.h"
#include "me/animation/Skeleton.h"
#include "me/assets/Mesh.h"

using namespace me;
using namespace me::anim;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
bool near(Vec3 a, Vec3 b, float eps = 1e-4f) { return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps); }
bool sameRotation(Quat a, Quat b) { return std::fabs(std::fabs(dot(a, b)) - 1.0f) < 1e-4f; }

// Two bones: a root at the origin and a child 1 m up. The child's box covers 0..1 m above it.
Skeleton makeArm() {
    Skeleton s;
    Bone root;
    root.name = "root";
    root.nameHash = nameHash(root.name);
    root.boundsMin = {-0.1f, 0, -0.1f};
    root.boundsMax = {0.1f, 1, 0.1f};
    Bone child;
    child.name = "tip";
    child.nameHash = nameHash(child.name);
    child.parent = 0;
    child.rest.translation = {0, 1, 0};
    child.inverseBind = inverse(toMatrix(child.rest));
    child.boundsMin = {-0.1f, 0, -0.1f};
    child.boundsMax = {0.1f, 1, 0.1f};
    s.bones = {root, child};
    return s;
}

void testMath() {
    std::printf("math\n");
    const Quat q = axisAngle({0, 1, 0}, 1.2f);
    BoneTransform t{{1, 2, 3}, q, {2, 2, 2}};
    const Mat34 m = toMatrix(t);
    const BoneTransform d = decompose(m);
    CHECK(near(d.translation, t.translation));
    CHECK(near(d.scale, t.scale));
    CHECK(sameRotation(d.rotation, q));
    const Mat34 i = inverse(m) * m;
    CHECK(near(i.point({0.3f, -2, 5}), {0.3f, -2, 5}));
    // quaternion and matrix rotate alike
    CHECK(near(rotate(q, {1, 0, 0}), toMatrix({{}, q, {1, 1, 1}}).vector({1, 0, 0})));
    // a quarter turn around Y takes +X to -Z
    CHECK(near(rotate(axisAngle({0, 1, 0}, 1.5707963f), {1, 0, 0}), {0, 0, -1}));
    CHECK(sameRotation(nlerp(q, Quat{}, 0.0f), q));
    CHECK(sameRotation(slerp(Quat{}, q, 1.0f), q));
}

void testSampling() {
    std::printf("sampling\n");
    const Skeleton arm = makeArm();
    AnimationClip clip;
    clip.name = "Bend";
    clip.nameHash = nameHash(clip.name);
    clip.sampleRate = 2.0f;
    clip.frameCount = 3;  // 0, 0.5, 1 s
    clip.duration = 1.0f;
    AnimationTrack tip;
    tip.bone = "tip";
    tip.boneHash = nameHash(tip.bone);
    tip.translations = {{0, 1, 0}};
    constexpr float kQuarter = 1.5707963f;  // 90 degrees
    tip.rotations = {Quat{}, axisAngle({0, 0, 1}, kQuarter * 0.5f), axisAngle({0, 0, 1}, kQuarter)};
    tip.scales = {{1, 1, 1}};
    AnimationTrack unknown = tip;
    unknown.bone = "tail";  // not in this skeleton: ignored
    unknown.boneHash = nameHash(unknown.bone);
    clip.tracks = {tip, unknown};
    const std::vector<int> map = mapTracks(clip, arm);
    CHECK(map.size() == 2 && map[0] == 1 && map[1] == -1);

    std::vector<BoneTransform> pose;
    sampleClip(clip, map, arm, 0.25f, true, pose);
    CHECK(pose.size() == 2);
    CHECK(sameRotation(pose[1].rotation, axisAngle({0, 0, 1}, kQuarter * 0.25f)));  // between keys 0 and 1
    sampleClip(clip, map, arm, 1.25f, true, pose);                         // wraps to 0.25
    CHECK(sameRotation(pose[1].rotation, axisAngle({0, 0, 1}, kQuarter * 0.25f)));
    sampleClip(clip, map, arm, 5.0f, false, pose);                         // held at the end
    CHECK(sameRotation(pose[1].rotation, axisAngle({0, 0, 1}, kQuarter)));

    // model space: the tip's end (1 m along its Y) after bending 90 degrees around Z points to -X
    sampleClip(clip, map, arm, 1.0f, false, pose);
    std::vector<Mat34> model;
    localToModel(arm, pose, model);
    CHECK(near(model[1].point({0, 1, 0}), {-1, 1, 0}, 1e-3f));
    // skinning palette: a vertex at the tip's bind position (0, 2, 0) follows the bone
    const Mat34 skin = model[1] * arm.bones[1].inverseBind;
    CHECK(near(skin.point({0, 2, 0}), {-1, 1, 0}, 1e-3f));

    Vec3 mn, mx;
    CHECK(posedBounds(arm, model, mn, mx));
    CHECK(mn.x <= -1.0f + 1e-3f && mx.y >= 1.0f - 1e-3f && mx.y < 1.2f);  // root box up to 1 m, the tip bent sideways
}

void testFiles() {
    std::printf("files\n");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "me_animation_tests";
    std::filesystem::create_directories(dir);

    const Skeleton arm = makeArm();
    std::string error;
    CHECK(writeSkeleton(dir / "a.skel", arm, &error));
    Skeleton back;
    CHECK(readSkeleton(dir / "a.skel", back, &error));
    CHECK(back.bones.size() == 2 && back.bones[1].name == "tip" && back.bones[1].parent == 0);
    CHECK(back.find("tip") == 1 && back.find("nope") == -1);
    CHECK(near(back.bones[1].rest.translation, {0, 1, 0}));
    CHECK(back.bones[0].hasBounds());

    AnimationClipSet set;
    AnimationClip c;
    c.name = "Idle";
    c.frameCount = 2;
    c.duration = 1.0f / 30.0f;
    AnimationTrack t;
    t.bone = "tip";
    t.translations = {{0, 1, 0}, {0, 1.1f, 0}};
    t.rotations = {Quat{}};
    t.scales = {{1, 1, 1}};
    c.tracks = {t};
    set.clips = {c};
    c.name = "Run";
    c.flags = 0;
    c.rootVelocity = {0, 0, -1.5f};
    set.clips.push_back(c);
    CHECK(writeClips(dir / "a.anim", set, &error));
    AnimationClipSet loaded;
    CHECK(readClips(dir / "a.anim", loaded, false, &error));
    CHECK(loaded.clips.size() == 2 && loaded.find("Run") && loaded.find("Idle"));
    CHECK(loaded.find("Run")->flags == 0 && loaded.find("Idle")->flags == kClipLoop);
    CHECK(loaded.clips[0].tracks.size() == 1 && loaded.clips[0].tracks[0].translations.size() == 2);
    CHECK(near(loaded.clips[1].tracks[0].translations[1], {0, 1.1f, 0}));
    CHECK(near(loaded.find("Run")->rootVelocity, {0, 0, -1.5f}) && near(loaded.find("Idle")->rootVelocity, {0, 0, 0}));
    CHECK(clipFileVersion(dir / "a.anim") == kClipFileVersion);
    AnimationClipSet meta;
    CHECK(readClips(dir / "a.anim", meta, true, &error));
    CHECK(meta.clips.size() == 2 && meta.clips[0].tracks.empty() && near(meta.clips[0].duration, 1.0f / 30.0f));

    // a skinned .mesh keeps its skin; a broken bone index is rejected
    MeshData mesh = makeCubeMesh();
    mesh.boneCount = 2;
    mesh.skin.assign(mesh.vertices.size(), SkinVertex{{1, 0, 0, 0}, {65535, 0, 0, 0}});
    CHECK(mesh.skinned());
    CHECK(writeMesh(dir / "a.mesh", mesh, &error));
    CHECK(meshFileVersion(dir / "a.mesh") == kMeshFileVersion);
    MeshData read;
    CHECK(readMesh(dir / "a.mesh", read, &error));
    CHECK(read.skinned() && read.boneCount == 2 && read.skin[3].joints[0] == 1);
    mesh.skin[0].joints[0] = 7;
    CHECK(writeMesh(dir / "b.mesh", mesh, &error));
    CHECK(!readMesh(dir / "b.mesh", read, &error));
    std::filesystem::remove_all(dir);
}

void testBlendTrees() {
    std::printf("blend trees\n");
    BlendTree t;
    t.motions = {{1, "Idle", 0.0f}, {1, "Run", 4.0f}, {1, "Walk", 1.5f}};  // out of order on purpose
    std::vector<float> w;
    blendWeights(t, 0.75f, 0, w);
    CHECK(near(w[0], 0.5f) && near(w[2], 0.5f) && near(w[1], 0.0f));
    blendWeights(t, 10.0f, 0, w);
    CHECK(near(w[1], 1.0f));
    blendWeights(t, -1.0f, 0, w);
    CHECK(near(w[0], 1.0f));
    // 2D: idle in the middle, four directions; weights add up to 1, the nearest wins
    BlendTree d;
    d.type = BlendTreeType::Freeform2D;
    for (auto [x, y] : {std::pair{0.f, 0.f}, {0.f, 1.f}, {0.f, -1.f}, {1.f, 0.f}, {-1.f, 0.f}}) d.motions.push_back({1, "m", 0, x, y});
    for (auto [x, y] : {std::pair{0.f, 0.f}, {0.f, 1.f}, {0.3f, 0.6f}, {-0.9f, 0.1f}, {2.f, 2.f}}) {
        blendWeights(d, x, y, w);
        float sum = 0;
        for (float v : w) sum += v;
        CHECK(near(sum, 1.0f));
    }
    blendWeights(d, 0, 0, w);
    CHECK(near(w[0], 1.0f));
    blendWeights(d, 0, 1, w);
    CHECK(near(w[1], 1.0f));
    blendWeights(d, 0, 0.5f, w);
    CHECK(near(w[0], 0.5f, 1e-3f) && near(w[1], 0.5f, 1e-3f));
    // JSON round trip
    BlendTree back;
    CHECK(BlendTree::fromJson(d.toJson(), back) && back.type == BlendTreeType::Freeform2D && back.motions.size() == 5 && near(back.motions[1].y, 1.0f));
}

}  // namespace

int main() {
    testBlendTrees();
    testMath();
    testSampling();
    testFiles();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

// Benchmark of package me.animation (no window, no GPU): what animation costs a client per frame
// and a server per tick, written to stdout as a Markdown table (docs/design/animation-editing-benchmark.md).
//
//   animation_bench [--frames N] [--quick]
//
// Cases:
//   bones/N         N skinned characters (60 bones) playing one clip
//   bones-fade/N    the same, cross-fading between two clips the whole time
//   bones-tree/N    the same, a 1D blend tree of two clips
// Run it in Release (build\Release\bin\animation_bench.exe).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/BlendTree.h"
#include "me/animation/Skeleton.h"
#include "me/assets/AssetDatabase.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;
using namespace me::anim;
namespace fs = std::filesystem;

namespace {

constexpr AssetId kCharacter = 0x0B0E5000000000A1ull;  // .skel + .anim (clips "Walk", "Run")
constexpr int kBones = 60;

double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// A humanoid-sized tree: a spine of 6, then limbs of 6 bones hanging off it.
Skeleton makeSkeleton() {
    Skeleton s;
    for (int i = 0; i < kBones; ++i) {
        Bone b;
        b.name = "bone" + std::to_string(i);
        b.nameHash = nameHash(b.name);
        b.parent = i == 0 ? -1 : (i < 6 ? i - 1 : ((i - 6) % 6 == 0 ? (i / 6) % 6 : i - 1));
        if (b.parent >= i) b.parent = i - 1;
        b.rest.translation = {0, 0.2f, 0};
        b.inverseBind = inverse(toMatrix(b.rest));
        b.boundsMin = {-0.05f, 0, -0.05f};
        b.boundsMax = {0.05f, 0.2f, 0.05f};
        s.bones.push_back(std::move(b));
    }
    return s;
}

AnimationClip makeClip(const char* name, float speed) {
    AnimationClip c;
    c.name = name;
    c.nameHash = nameHash(c.name);
    c.duration = 1.0f;
    c.sampleRate = 30.0f;
    c.frameCount = 31;
    for (int b = 0; b < kBones; ++b) {
        AnimationTrack t;
        t.bone = "bone" + std::to_string(b);
        t.boneHash = nameHash(t.bone);
        for (uint32_t f = 0; f < c.frameCount; ++f) {
            const float a = std::sin(static_cast<float>(f) / 30.0f * 6.283f * speed + static_cast<float>(b)) * 0.5f;
            t.rotations.push_back(axisAngle(normalize(Vec3{0.3f, 1, 0.2f}), a));
        }
        t.translations = {{0, 0.2f, 0}};
        t.scales = {{1, 1, 1}};
        c.tracks.push_back(std::move(t));
    }
    return c;
}

struct Project {
    fs::path root;
    AssetDatabase db;
    AssetId tree = 0;
    bool open() {
        root = fs::temp_directory_path() / "me_animation_bench";
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "Assets", ec);
        // a 1D blend tree of the two clips
        BlendTree t;
        t.motions = {{kCharacter, "Walk", 0.0f}, {kCharacter, "Run", 1.0f}};
        if (!writeBlendTree(root / "Assets" / "Locomotion.blendtree", t)) return false;
        if (!db.open(root)) return false;
        setActiveAssets(&db);
        tree = db.findByPath(root / "Assets" / "Locomotion.blendtree") ? db.findByPath(root / "Assets" / "Locomotion.blendtree")->id : 0;
        AnimationClipSet set;
        set.clips = {makeClip("Walk", 1.0f), makeClip("Run", 2.0f)};
        return writeSkeleton(db.importedPath(kCharacter, ".skel"), makeSkeleton()) && writeClips(db.importedPath(kCharacter, ".anim"), set) && tree != 0;
    }
    ~Project() {
        setActiveAssets(nullptr);
        AnimationAssets::instance().clear();
        db.close();
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

struct Result {
    std::string name;
    int entities = 0;
    double msPerFrame = 0;
};

// Average milliseconds of AnimationSystem::update over `frames` frames (after 10 warm-up frames).
template <class Setup, class Each>
Result runClient(const char* name, int count, int frames, Setup setup, Each each) {
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerRenderComponents(reg);
    registerAnimationComponents(reg);
    reg.finalize();
    World world(reg);
    std::vector<EntityId> list;
    for (int i = 0; i < count; ++i) {
        const EntityId e = world.create();
        world.add<Transform>(e);
        setup(world, e, i);
        list.push_back(e);
    }
    AnimationSystem system(world);
    const float dt = 1.0f / 60.0f;
    for (int f = 0; f < 10; ++f) {
        each(world, list, f);
        system.update(world, dt);
    }
    const double start = nowMs();
    for (int f = 0; f < frames; ++f) {
        each(world, list, f + 10);
        system.update(world, dt);
    }
    return {name, count, (nowMs() - start) / frames};
}

void character(World& world, EntityId e, const char* clip) {
    const ComponentRegistry& reg = world.registry();
    auto* model = static_cast<Model*>(world.add(reg.idOf(kModelName), e));
    model->mesh = kCharacter;
    auto* player = static_cast<AnimationPlayer*>(world.add(reg.idOf(kAnimationPlayerName), e));
    std::strncpy(player->clip, clip, sizeof(player->clip) - 1);
}

}  // namespace

int main(int argc, char** argv) {
    int frames = 300;
    bool quick = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--quick") == 0) quick = true;
    }
    if (quick) frames = 20;
    Project project;
    if (!project.open()) {
        std::printf("cannot write the benchmark's project\n");
        return 1;
    }
    std::vector<Result> results;
    const int counts[] = {100, 1000};
    for (int n : counts) {
        results.push_back(runClient("bones (one clip)", n, frames, [](World& w, EntityId e, int) { character(w, e, "Walk"); },
                                    [](World&, std::vector<EntityId>&, int) {}));
        // a cross-fade the whole time: the clip changes every 0.1 s, fades last 0.2 s
        results.push_back(runClient(
            "bones (cross-fade)", n, frames, [](World& w, EntityId e, int) { character(w, e, "Walk"); },
            [](World& w, std::vector<EntityId>& list, int f) {
                if (f % 6) return;
                const ComponentId id = w.registry().idOf(kAnimationPlayerName);
                for (EntityId e : list) {
                    auto* p = static_cast<AnimationPlayer*>(w.get(id, e));
                    std::strncpy(p->clip, (f / 6) % 2 ? "Run" : "Walk", sizeof(p->clip) - 1);
                }
            }));
        const AssetId tree = project.tree;
        results.push_back(runClient(
            "bones (blend tree, 2 clips)", n, frames,
            [tree](World& w, EntityId e, int) {
                character(w, e, "");
                static_cast<AnimationPlayer*>(w.get(w.registry().idOf(kAnimationPlayerName), e))->clips = tree;
                auto* params = static_cast<me::AnimationParameters*>(w.add(w.registry().idOf(kAnimationParametersName), e));
                params->name0 = nameHash("Speed");
                params->value0 = 0.5f;
            },
            [](World&, std::vector<EntityId>&, int) {}));
    }

    std::printf("| case | entities | ms / frame (client) | us / entity |\n|---|---:|---:|---:|\n");
    for (const Result& r : results)
        std::printf("| %s | %d | %.3f | %.2f |\n", r.name.c_str(), r.entities, r.msPerFrame, r.msPerFrame * 1000.0 / std::max(1, r.entities));
    return 0;
}

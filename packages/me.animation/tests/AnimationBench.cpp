// Benchmark of package me.animation (no window, no GPU): what animation costs a client per frame
// and a server per tick, written to stdout as Markdown tables (docs/design/animation-editing-benchmark.md).
//
//   animation_bench [--frames N] [--quick]
//
// Cases:
//   bones/N         N skinned characters (60 bones) playing one clip
//   bones-fade/N    the same, cross-fading between two clips the whole time
//   bones-tree/N    the same, a 1D blend tree of two clips
//   animator/N      the same through an animator controller: the base layer only, then with an override
//                   layer on half the bones and an additive layer on all of them
//   properties/N    N entities without a skeleton playing a .clip with 4 float tracks (client and server)
//   sampling        a pose of a clip with compressed keys against one key per frame, and the memory of both
//   curves          evaluating source curves (Hermite) against sampled tracks, per channel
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
#include "me/animation/AnimatorController.h"
#include "me/animation/BlendTree.h"
#include "me/animation/ClipSource.h"
#include "me/animation/PlayHistory.h"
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

// A component with four animated floats (a light: intensity, range, two color channels).
struct BenchLight {
    float intensity = 0, range = 0, red = 0, green = 0;
};
constexpr const char* kBenchLightName = "Bench.Light";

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

// A looping 2 s clip with four smooth float tracks of BenchLight (9 keys each).
ClipSource lightClip() {
    ClipSource c;
    c.name = "Flicker";
    c.length = 2.0f;
    for (const char* field : {"intensity", "range", "red", "green"}) {
        SourceTrack t;
        t.component = kBenchLightName;
        t.field = field;
        t.curves.resize(1);
        for (int k = 0; k <= 8; ++k) t.curves[0].setKey(static_cast<float>(k) * 0.25f, std::sin(static_cast<float>(k)) * 100.0f);
        c.tracks.push_back(std::move(t));
    }
    return c;
}

struct Project {
    fs::path root;
    AssetDatabase db;
    AssetId tree = 0, flicker = 0, base = 0, layered = 0, overrideOnly = 0, additiveOnly = 0;
    bool open() {
        root = fs::temp_directory_path() / "me_animation_bench";
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "Assets", ec);
        // a 1D blend tree of the two clips
        BlendTree t;
        t.motions = {{kCharacter, "Walk", 0.0f}, {kCharacter, "Run", 1.0f}};
        if (!writeBlendTree(root / "Assets" / "Locomotion.blendtree", t)) return false;
        if (!writeClipSource(root / "Assets" / "Flicker.clip", lightClip())) return false;
        if (!db.open(root)) return false;
        setActiveAssets(&db);
        if (const AssetInfo* info = db.findByPath(root / "Assets" / "Locomotion.blendtree")) tree = info->id;
        if (const AssetInfo* info = db.findByPath(root / "Assets" / "Flicker.clip")) flicker = info->id;
        importOutdatedClips(db, true);
        AnimationClipSet set;
        set.clips = {makeClip("Walk", 1.0f), makeClip("Run", 2.0f)};
        // controllers: walking alone, and walking with an override layer (bones 30.. and below) and an additive one
        auto state = [](const char* name, const char* clip) {
            AnimatorStateDef s;
            s.name = name;
            s.hash = nameHash(name);
            s.motion = kCharacter;
            s.clip = clip;
            return s;
        };
        AnimatorController c;
        c.states.push_back(state("Walk", "Walk"));
        if (!writeAnimatorController(root / "Assets" / "Base.animator", c)) return false;
        AnimatorLayer upper;
        upper.name = "Upper";
        upper.mask.bones = {"bone6", "bone18", "bone30"};
        upper.machine.states.push_back(state("Run", "Run"));
        AnimatorLayer add;
        add.name = "Breath";
        add.blend = LayerBlend::Additive;
        add.weight = 0.5f;
        add.machine.states.push_back(state("Run", "Run"));
        c.layers = {upper};
        c.shareParameters();
        if (!writeAnimatorController(root / "Assets" / "Override.animator", c)) return false;
        c.layers = {add};
        c.shareParameters();
        if (!writeAnimatorController(root / "Assets" / "Additive.animator", c)) return false;
        c.layers = {upper, add};
        c.shareParameters();
        if (!writeAnimatorController(root / "Assets" / "Layered.animator", c)) return false;
        db.refresh();
        if (const AssetInfo* info = db.findByPath(root / "Assets" / "Override.animator")) overrideOnly = info->id;
        if (const AssetInfo* info = db.findByPath(root / "Assets" / "Additive.animator")) additiveOnly = info->id;
        if (const AssetInfo* info = db.findByPath(root / "Assets" / "Base.animator")) base = info->id;
        if (const AssetInfo* info = db.findByPath(root / "Assets" / "Layered.animator")) layered = info->id;
        return writeSkeleton(db.importedPath(kCharacter, ".skel"), makeSkeleton()) && writeClips(db.importedPath(kCharacter, ".anim"), set) && tree != 0 &&
               flicker != 0 && base != 0 && layered != 0;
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

ComponentRegistry& benchRegistry() {
    static ComponentRegistry reg = [] {
        ComponentRegistry r;
        registerBuiltins(r);
        registerRenderComponents(r);
        registerAnimationComponents(r);
        r.add<BenchLight>(kBenchLightName, {ME_FIELD(BenchLight, intensity, Float, Unreliable), ME_FIELD(BenchLight, range, Float, Unreliable),
                                            ME_FIELD(BenchLight, red, Float, Reliable), ME_FIELD(BenchLight, green, Float, Reliable)});
        r.finalize();
        return r;
    }();
    return reg;
}

// Average milliseconds of System::update over `frames` frames (after 10 warm-up frames).
template <class System, class Setup, class Each>
Result runSystem(const char* name, int count, int frames, float dt, Setup setup, Each each) {
    World world(benchRegistry());
    std::vector<EntityId> list;
    for (int i = 0; i < count; ++i) {
        const EntityId e = world.create();
        world.add<Transform>(e);
        setup(world, e, i);
        list.push_back(e);
    }
    System system(world);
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

template <class Setup, class Each>
Result runClient(const char* name, int count, int frames, Setup setup, Each each) {
    return runSystem<AnimationSystem>(name, count, frames, 1.0f / 60.0f, setup, each);
}

void character(World& world, EntityId e, const char* clip) {
    const ComponentRegistry& reg = world.registry();
    auto* model = static_cast<Model*>(world.add(reg.idOf(kModelName), e));
    model->mesh = kCharacter;
    auto* player = static_cast<AnimationPlayer*>(world.add(reg.idOf(kAnimationPlayerName), e));
    std::strncpy(player->clip, clip, sizeof(player->clip) - 1);
}

// Evaluating source curves (what a run time of Hermite segments would do) against sampled tracks.
void curvesBench(const AnimationClip& compiled, const ClipSource& source) {
    constexpr int kSamples = 2000000;
    float sink = 0;
    double start = nowMs();
    for (int i = 0; i < kSamples; ++i) {
        const float t = static_cast<float>(i % 2000) * 0.001f;
        for (const SourceTrack& track : source.tracks) sink += track.curves[0].evaluate(t);
    }
    const double hermite = (nowMs() - start) * 1e6 / (static_cast<double>(kSamples) * static_cast<double>(source.tracks.size()));
    start = nowMs();
    for (int i = 0; i < kSamples; ++i) {
        const float t = static_cast<float>(i % 2000) * 0.001f;
        const ClipFrame f = clipFrame(compiled, t, true);
        for (const PropertyTrack& track : compiled.properties) {
            float v = 0;
            sampleProperty(track, f, &v);
            sink += v;
        }
    }
    const double sampled = (nowMs() - start) * 1e6 / (static_cast<double>(kSamples) * static_cast<double>(compiled.properties.size()));
    size_t keys = 0, samples = 0;
    for (const SourceTrack& track : source.tracks) keys += track.curves[0].keys.size();
    for (const PropertyTrack& track : compiled.properties) samples += track.samples.size();
    std::printf("\n| curves (one float channel) | ns / value | bytes / channel (2 s clip) |\n|---|---:|---:|\n");
    std::printf("| Hermite segments (9 keys) | %.1f | %zu |\n", hermite, keys * sizeof(CurveKey) / source.tracks.size());
    std::printf("| samples, 30 Hz | %.1f | %zu |\n", sampled, samples * sizeof(float) / compiled.properties.size());
    if (sink == 12345.0f) std::printf(" ");
}

// Sampling clips whose keys stay compressed (ClipLoad::Sampling, what plays) against one key per frame (ClipLoad::All,
// what tools read): one clip over and over, and 64 clips in turn (a crowd: the keys do not all fit the caches).
void samplingBench(const fs::path& folder) {
    const Skeleton skeleton = makeSkeleton();
    AnimationClipSet set;
    for (int i = 0; i < 64; ++i) {
        AnimationClip c = makeClip(("Clip" + std::to_string(i)).c_str(), 1.0f);
        c.frameCount = 301, c.duration = 10.0f;
        for (size_t b = 0; b < c.tracks.size(); ++b) {
            c.tracks[b].rotations.clear();
            for (uint32_t f = 0; f < c.frameCount; ++f) {
                const float t = static_cast<float>(f) / 30.0f, p = static_cast<float>(b) + static_cast<float>(i) * 0.37f;
                const float a = std::sin(t * 6.283f + p) * 0.4f + std::sin(t * 14.1f + p * 1.7f) * 0.1f;
                c.tracks[b].rotations.push_back(axisAngle(normalize(Vec3{0.3f, 1, 0.2f}), a));
            }
        }
        c.tracks[0].translations.clear();
        for (uint32_t f = 0; f < c.frameCount; ++f) c.tracks[0].translations.push_back({0, 1.0f + 0.03f * std::sin(static_cast<float>(f) * 0.42f), 0});
        set.clips.push_back(std::move(c));
    }
    const fs::path file = folder / "sampling.anim";
    std::string error;
    if (!writeClips(file, set, &error)) return;
    std::printf("\n| sampling a pose (60 bones, 10 s clips) | one clip, us | 64 clips in turn, us | keys of a clip, KB | reading a clip, us |\n|---|---:|---:|---:|---:|\n");
    float sink = 0;
    for (ClipLoad load : {ClipLoad::All, ClipLoad::Sampling}) {
        AnimationClipSet read;
        const double loadStart = nowMs();
        for (int i = 0; i < 5; ++i)
            if (!readClips(file, read, load, &error)) return;
        const double loading = (nowMs() - loadStart) * 1000.0 / (5.0 * 64.0);
        size_t bytes = 0;
        for (const AnimationClip& c : read.clips) {
            bytes += c.packed.channels.size() * sizeof(PackedKeys::Channel) + c.packed.blocks.size() * sizeof(PackedKeys::Block) + c.packed.keys.size() * 2;
            for (const AnimationTrack& t : c.tracks) bytes += t.translations.size() * sizeof(Vec3) + t.rotations.size() * sizeof(Quat) + t.scales.size() * sizeof(Vec3);
        }
        const std::vector<int> map = mapTracks(read.clips[0], skeleton);
        std::vector<BoneTransform> pose;
        double us[2] = {};
        constexpr int kPoses = 200000;
        for (int many = 0; many < 2; ++many) {
            const double start = nowMs();
            for (int i = 0; i < kPoses; ++i) {
                sampleClip(read.clips[many ? static_cast<size_t>(i % 64) : 0], map, skeleton, static_cast<float>(i % 9973) * 0.00131f, true, pose);
                sink += pose[7].rotation.x;
            }
            us[many] = (nowMs() - start) * 1000.0 / kPoses;
        }
        std::printf("| %s | %.2f | %.2f | %.0f | %.0f |\n", load == ClipLoad::All ? "a key per frame" : "compressed", us[0], us[1],
                    static_cast<double>(bytes) / 64.0 / 1024.0, loading);
    }
    // what the server's history of a recorded character costs a tick
    std::vector<PlayHistory> histories(1000);
    const std::vector<PlayedLayer> layers(2);
    for (PlayHistory& h : histories) h.record(0, layers, 62);
    const double start = nowMs();
    for (Tick t = 1; t <= 1000; ++t)
        for (PlayHistory& h : histories) h.record(t, layers, 62);
    std::printf("\nhistory of what played, 2 layers: %.1f ns a tick and character, %.1f KB for 1 s at 60 Hz\n", nowMs() - start,
                static_cast<double>(histories[0].bytes()) / 1024.0);
    if (sink == 12345.0f) std::printf(" ");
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
    auto none = [](World&, std::vector<EntityId>&, int) {};
    const int counts[] = {100, 1000};
    for (int n : counts) {
        results.push_back(runClient("bones (one clip)", n, frames, [](World& w, EntityId e, int) { character(w, e, "Walk"); }, none));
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
            none));
        for (const auto& [label, controller] : {std::pair{"bones (animator, base layer)", project.base}, std::pair{"bones (animator, + override layer, 1/2 of bones)", project.overrideOnly},
              std::pair{"bones (animator, + additive layer)", project.additiveOnly}, std::pair{"bones (animator, + both layers)", project.layered}})
            results.push_back(runClient(
                label, n, frames,
                [controller](World& w, EntityId e, int) {
                    auto* model = static_cast<Model*>(w.add(w.registry().idOf(kModelName), e));
                    model->mesh = kCharacter;
                    static_cast<Animator*>(w.add(w.registry().idOf(kAnimatorName), e))->controller = controller;
                },
                none));
    }
    // property clips: entities without a skeleton (a light flickering), client per frame and server per tick
    const AssetId flicker = project.flicker;
    auto light = [flicker](World& w, EntityId e, int i) {
        w.add<BenchLight>(e);
        auto* p = static_cast<AnimationPlayer*>(w.add(w.registry().idOf(kAnimationPlayerName), e));
        p->clips = flicker;
        p->flags = kAnimationLoopFromClip;
        p->startTime = static_cast<float>(i % 17) * 0.1f;
    };
    for (int n : {1000, 10000}) {
        results.push_back(runClient("properties, 4 tracks (client)", n, frames, light, none));
        results.push_back(runSystem<AnimationServerSystem>("properties, 4 tracks (server tick)", n, frames, 1.0f / 20.0f, light, none));
    }
    results.push_back(runClient("AnimationPlayer without a clip", 10000, frames,
                                [](World& w, EntityId e, int) { w.add(w.registry().idOf(kAnimationPlayerName), e); }, none));

    std::printf("| case | entities | ms / frame or tick | us / entity |\n|---|---:|---:|---:|\n");
    for (const Result& r : results)
        std::printf("| %s | %d | %.3f | %.3f |\n", r.name.c_str(), r.entities, r.msPerFrame, r.msPerFrame * 1000.0 / std::max(1, r.entities));
    AnimationClip compiled;
    compileClip(lightClip(), compiled);
    curvesBench(compiled, lightClip());
    samplingBench(project.root);
    return 0;
}

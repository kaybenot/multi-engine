#pragma once
// The still world around a place as light travels through it, kept up to date while the game runs (docs/design/generated-light.md).
// Nothing has to tell it that the world changed: it looks through the static models, the pieces of terrains and the lamps a bit
// every frame, compares them with what it saw before, and makes the scene again on a job when something differs.
//
//   LiveScene live(tracer->needsTrees());
//   live.update(world, camera, settings, seconds);      // every frame, on the thread that owns the world; never waits
//   if (LiveScene::Result r; live.take(r))              // now and then: a new scene, and where it differs from the last one
//       scene = tracer->createScene(std::move(r.data));
//
// What moves all the time is not in it (Static marker, LightBaking), and neither are the sun and the light of the sky: probes
// keep what they get of those apart (ProbeTile::response).
#include <future>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/lightbaking/BakeScene.h"

namespace me::lightbaking {

struct LiveSceneSettings {
    float range = 96.0f;       // m around the place, on the ground
    float groundCell = 2.0f;   // m: BakeSceneSettings::groundCell
    float detail = 0.25f;      // m: BakeSceneSettings::detail
    float interval = 0.25f;    // s between two looks at the world, at least; a change is noticed after one, at the latest two
    uint32_t perFrame = 4096;  // models looked at in a frame
    uint32_t textureSize = 64; // pixels a side: RayBuildSettings::textureSize
    /// Prefabs with a bake of their own: what lies entirely in one is left out.
    std::vector<BakeBox> without;
};

/// A box along the world's axes.
struct WorldBox {
    WorldPosition min, max;
};

class LiveScene {
public:
    /// `trees`: the device has no ray tracing hardware (PathTracer::needsTrees).
    explicit LiveScene(bool trees);
    ~LiveScene();
    LiveScene(const LiveScene&) = delete;
    LiveScene& operator=(const LiveScene&) = delete;

    /// `place`: what the scene is around. It moves on in steps of a quarter of the range, so the scene reaches at least three
    /// quarters of `range` beyond it. The same world every time.
    void update(const World& world, const WorldPosition& place, const LiveSceneSettings& settings, float seconds);

    struct Result {
        raytracing::RaySceneData data;
        WorldPosition origin;  // positions in `data` count from here
        float range = 0.0f;    // m around the origin
        /// Where it differs from the result before; the first one: empty, everything is new. What only came into range or
        /// left it does not count.
        std::vector<WorldBox> changed;
        bool first = false;
        size_t instances = 0, lamps = 0;
    };
    /// The newest scene, once. False: nothing new.
    bool take(Result& out);
    /// A scene is being made, or files it needs are on their way.
    bool busy() const;
    /// What could not be used, of the last scene.
    const std::vector<std::string>& notes() const { return notes_; }
    uint64_t cacheBytes() const { return cacheBytes_; }

private:
    struct Shared;
    struct Lamp {
        uint64_t seen = 0;           // how it was at the last look
        WorldPosition seenAt;
        uint32_t still = 0;          // looks since it was different
        bool moved = false;          // it was carried around: it counts only after it stood still for a while
        uint64_t used = 0;           // the stamp of `light`; 0: the scene does without it
        raytracing::RayLight light;  // its position counts from `at`
        WorldPosition at;
        uint64_t look = 0;
    };
    void lookAtLamps(const World& world, const LiveSceneSettings& settings);
    void start(const World& world, const LiveSceneSettings& settings);

    std::shared_ptr<Shared> shared_;  // with the job
    std::future<void> job_;
    std::vector<std::string> notes_;
    uint64_t cacheBytes_ = 0;
    bool trees_ = false, started_ = false, missing_ = false, wanted_ = false;
    WorldPosition origin_;
    float range_ = 0.0f;
    float again_ = 0.0f, waited_ = 0.0f;  // s until files that were missing are asked for again: twice as long every time
    float since_ = 1e9f;              // s since the last look began
    size_t next_ = 0;                 // of the models: where this look goes on
    bool looking_ = false;
    uint64_t sum_ = 0, lastSum_ = 0;  // of the stamps of what this look, the last scene saw
    uint64_t lampSum_ = 0, lastLampSum_ = 0, look_ = 0;
    std::unordered_map<EntityId, Lamp> lamps_;
};

}  // namespace me::lightbaking

#pragma once
// The shader warm-up (docs/design/pipeline-cache.md): a list of pipelines to make before they are
// needed — the engine's, a map's materials and effects, recorded keys, the project's Always Warm
// list — worked through on the main thread in small steps (update(), once per frame within a time
// budget) while the pipelines compile on the pipeline threads. The game shows a loading or
// "preparing shaders" screen meanwhile (or keeps playing, for a background warm-up).
//
//   ShaderWarmup warmup(renderer);
//   ShaderWarmup::Request r;
//   r.scope = ShaderWarmup::kEngine | ShaderWarmup::kMaterials;
//   r.materials = mapAssetReferences(map, content, assets, {AssetType::Material, AssetType::ShaderGraph});
//   const uint64_t id = warmup.begin(std::move(r));
//   // every frame:
//   warmup.update(4.0);  // ms of main-thread work at most
//   if (warmup.wantsWarmupFrame()) { rhi::AsyncPipelines async(device); renderer.render(...); warmup.warmupFrameDone(); }
//   if (warmup.done(id)) device.setPipelinePhase(rhi::PipelinePhase::Gameplay);
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "me/render/SceneRenderer.h"

namespace me::render {

class ShaderWarmup {
public:
    // What a request warms up (C#: WarmupScope).
    static constexpr uint32_t kEngine = 1;       ///< the engine's pipelines for the current settings
    static constexpr uint32_t kMaterials = 2;    ///< Request::materials and Request::effects (a map's)
    static constexpr uint32_t kRecorded = 4;     ///< Request::recipes (ProjectSettings / Content PipelineKeys.txt)
    static constexpr uint32_t kAlwaysWarm = 8;   ///< (assets the caller resolved into materials / effects)
    static constexpr uint32_t kLoaded = 16;      ///< every material already loaded (after a settings change)
    static constexpr uint32_t kWarmupFrame = 32; ///< frames rendered inside rhi::AsyncPipelines at the end (kWarmupFrames)
    /// The warm-up frames: the first after a camera cut, the second continuing it, so passes that need a
    /// previous frame (object motion vectors, temporal history) are drawn too.
    static constexpr uint32_t kWarmupFrames = 2;

    struct Request {
        uint32_t scope = kEngine;
        std::vector<uint64_t> materials;  ///< material / shader graph assets
        std::vector<uint64_t> effects;    ///< visual effect assets
        std::vector<SceneRenderer::PipelineRecipe> recipes;
        std::string label;                ///< for the log ("map Crypt", "first launch")
    };

    explicit ShaderWarmup(SceneRenderer& renderer) : renderer_(renderer) {}

    /// Queues a request (runs after the ones before it). Returns its id (never 0).
    uint64_t begin(Request request);
    /// Stops asking for more pipelines of a request (the ones already compiling finish).
    void cancel(uint64_t id);
    void cancelAll();
    /// Main thread, once per frame: works through the queue for at most `budgetMs`.
    void update(double budgetMs);
    /// The current request wants its warm-up frame: render one frame inside rhi::AsyncPipelines,
    /// then call warmupFrameDone() (no camera: call it anyway, nothing is lost but coverage).
    bool wantsWarmupFrame() const;
    void warmupFrameDone();

    bool running() const { return !queue_.empty(); }
    /// 0..1 over every request queued since the queue was last empty (1 when nothing runs). Never
    /// goes back while requests run, even when a step adds pipelines to compile or a request is queued.
    float progress() const;
    float progress(uint64_t id) const;  ///< 1 when done, cancelled or unknown; never goes back
    bool done(uint64_t id) const;
    /// What the current step is doing ("Engine", "Materials 12 / 40", "Compiling 37 pipelines").
    std::string status() const;

    struct Finished {
        uint64_t id = 0;
        std::string label;
        double seconds = 0;
        uint64_t pipelines = 0;  ///< made while it ran (all threads)
        bool cancelled = false;
    };
    /// Called (main thread) when a request has finished (its pipelines compiled).
    void setOnFinished(std::function<void(const Finished&)> fn) { onFinished_ = std::move(fn); }

    /// The process's warm-up (the game client's, the editor's): what the C# API talks to. Null on
    /// processes without a renderer.
    static ShaderWarmup* main();
    static void setMain(ShaderWarmup* warmup);

private:
    struct Job {
        uint64_t id = 0;
        Request request;
        enum class Step : uint8_t { Engine, Loaded, Materials, Effects, Recipes, Frame, Compile, Done } step = Step::Engine;
        size_t index = 0;          // into the current step's list
        size_t total = 0;          // steps to do (materials + effects + recipes + 1 engine + 1 frame)
        size_t completed = 0;
        uint64_t createdAtStart = 0, backgroundAtStart = 0;
        double startTime = 0;
        bool cancelled = false;
        bool frameWanted = false;
        uint32_t framesDone = 0;
        mutable float shown = 0;   // the highest progress reported so far (progress never goes back)
    };
    void advance(Job& job);  // to the next step that has work
    float jobProgress(const Job& job) const;
    void finish(Job& job);

    SceneRenderer& renderer_;
    std::vector<Job> queue_;
    // progress() over a run of requests (from the queue's first request until it is empty again)
    size_t runRequests_ = 0, runFinished_ = 0;
    mutable float runShown_ = 0;
    std::vector<uint64_t> finished_;  // ids done (for done()), the latest 64
    uint64_t nextId_ = 1;
    std::function<void(const Finished&)> onFinished_;
};

}  // namespace me::render

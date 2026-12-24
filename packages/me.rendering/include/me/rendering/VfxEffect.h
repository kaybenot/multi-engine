#pragma once
// A visual effect as the game loads it (package me.vfx).
//
//   Assets/VFX/Fire.vfx          VFX Graph (JSON, edited in the editor's VFX Graph window)
//      -> Library/Imported/<id>.vfxc   CompiledEffect: per particle system its compute kernels
//                                      (SPIR-V), its outputs (compiled shaders that draw the
//                                      particles), its spawn program (CPU) and the effect's
//                                      exposed properties
//
// Like shader graphs, effects are compiled in the editor only; games load the .vfxc.
//
// How an effect runs (package me.vfx's renderer extension in the Universal Render Pipeline, packages/me.vfx/render/Vfx.h):
//   - the CPU evaluates the spawn program of every system each frame (rates, bursts, loops,
//     events sent from game code) and only hands the GPU a count to spawn;
//   - the GPU simulates (compute): Update of the living particles, Initialize of the new ones,
//     GPU events (particles spawning particles in another system), particle lights;
//   - per view: particle lights are binned into the clustered forward grid (so every lit
//     material sees them), transparent outputs are sorted back to front;
//   - outputs draw in the opaque pass (opaque / alpha-clipped) or among the transparent
//     objects (blended, sorted with them by distance).
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "me/assets/Material.h"
#include "me/core/Math.h"
#include "me/core/Types.h"

namespace me::vfx {

inline constexpr uint32_t kMaxOutputs = 8;           // outputs per system (the counters' layout in the shaders)
inline constexpr uint32_t kMaxEventTargets = 4;      // systems one system can spawn into (GPU events)
inline constexpr uint32_t kEventStride = 4;          // float4 per GPU event (position + age, velocity + lifetime, color, extra)
inline constexpr uint32_t kCountersPerSystem = 64;   // uints of an instance's counter block per system (see me_vfx.slang)
inline constexpr uint32_t kMaxCapacity = 1u << 22;   // particles per system (65535 groups of 64: what every GPU can dispatch)
inline constexpr uint32_t kMaxSortedCapacity = 1u << 21;  // sorted outputs: systems up to this capacity (a power of two)

// A value of a spawn block: a constant, or one of the effect's exposed properties (overridable
// per instance).
struct EffectValue {
    std::array<float, 4> constant{0, 0, 0, 0};
    int32_t property = -1;  // index into CompiledEffect::properties (-1: the constant)
};

enum class SpawnBlockType : uint8_t {
    ConstantRate,   // a: particles per second
    SingleBurst,    // a: count, b: delay (seconds after the loop starts)
    PeriodicBurst,  // a: count, b: delay of the first, c: period (seconds)
    VariableRate,   // a: min rate, b: max rate, c: seconds between changes
    PerDistance,    // a: particles per meter the effect moves
};

struct SpawnBlock {
    SpawnBlockType type = SpawnBlockType::ConstantRate;
    EffectValue a, b, c;
};

// One Spawn context: when it runs (events), for how long (loops) and what it spawns.
struct SpawnContext {
    std::vector<SpawnBlock> blocks;
    std::vector<std::string> startEvents{"OnPlay"};
    std::vector<std::string> stopEvents{"OnStop"};
    float duration = 0.0f;   // seconds per loop, 0 = infinite
    int32_t loops = 0;       // 0 = infinite
    float delay = 0.0f;      // seconds before each loop
};

// An event that spawns straight into Initialize (Event context -> Initialize): `count`
// particles, with the event's position / color / velocity as their source attributes.
struct DirectEvent {
    std::string name;
    uint32_t count = 1;
};

// Strip: a ribbon through each particle's last positions (trails of projectiles, swords, comets).
enum class OutputKind : uint8_t { Quad, Mesh, Light, Strip };
constexpr uint32_t kMaxTrailPoints = 4096;

struct EffectOutput {
    OutputKind kind = OutputKind::Quad;
    std::string name;
    CompiledShader shader;    // vertexSource = ParticleQuad / ParticleMesh; empty for lights
    uint64_t mesh = 0;        // Mesh outputs: the model asset
    bool sort = false;        // back to front per view (blended outputs)
    bool sceneDepth = false;  // reads the scene depth (soft particles)
    bool sceneColor = false;  // reads the scene color behind (distortion)
    bool castShadows = false; // opaque mesh outputs: drawn into the main light's shadow cascades
};

struct EffectSystem {
    std::string name;
    uint32_t capacity = 1024;
    bool worldSpace = false;         // particles live in world space (else: they move with the effect)
    Vec3 boundsCenter{0, 1, 0};      // local space: culling, sorting between transparent objects
    Vec3 boundsSize{4, 4, 4};
    uint32_t stride = 2;             // float4 per particle
    std::vector<uint32_t> initSpirv;    // entry point "csInit"
    std::vector<uint32_t> updateSpirv;  // entry point "csUpdate"
    /// The same kernels for the renderer's Compat tier (SPIR-V 1.3, ME_TIER_COMPAT=1); empty in
    /// effects compiled before the tier existed (reimport them).
    std::vector<uint32_t> initSpirvCompat, updateSpirvCompat;
    /// The same kernels for WebGPU (WGSL text in zero-padded words); empty in older effects.
    std::vector<uint32_t> initWgsl, updateWgsl;
    std::vector<SpawnContext> spawners;
    std::vector<DirectEvent> directEvents;
    int32_t eventParent = -1;           // spawned by GPU events of this system (-1: none)
    std::vector<uint32_t> eventTargets; // systems this one spawns into (GPU events), at most kMaxEventTargets
    std::vector<EffectOutput> outputs;
    bool lights = false;                // emits particle lights (Output Particle Light)
    bool depthCollision = false;        // reads last frame's scene depth (Collide with Depth Buffer)
    // Strip outputs: every particle remembers its last `trailPoints` positions (world space), one
    // every `trailInterval` seconds (0: every frame). 0 points: no trail memory.
    uint32_t trailPoints = 0;
    float trailInterval = 0.0f;
    // Position: Mesh: the mesh sampled (a model asset), or the model of the entity playing the
    // effect (skinned: as posed this frame).
    uint64_t sampleMesh = 0;
    bool sampleEntity = false;
    // Farther from the camera than this (m) it spawns fewer particles, none at twice it (0: off).
    float lodDistance = 0.0f;
};

struct CompiledEffect {
    std::string name;
    std::vector<ShaderProperty> properties;  // exposed + internal (textures picked on nodes), one float4 each
    uint32_t uniformBytes = 16;
    CompiledShader propertyShader;           // holds the properties for the simulation (never drawn)
    std::vector<EffectSystem> systems;

    int findProperty(const std::string& nameOrReference) const;
    /// Makes the Compat tier's kernels and shaders the ones the renderer uses (on a Compat device).
    /// False when the effect has none (compiled before the tier existed).
    bool useCompatStages();
    /// The same with the WebGPU kernels and shaders (on a WebGPU device).
    bool useWebGpuStages();
};

bool writeCompiledEffect(const std::filesystem::path& path, const CompiledEffect& effect, std::string* error = nullptr);
bool readCompiledEffect(const std::filesystem::path& path, CompiledEffect& effect, std::string* error = nullptr);

// ------------------------------------------------------------------------------------ overrides

// Values of exposed properties for one instance: "Rate=40;Color=1,0.5,0.2,1" (the VisualEffect
// component's `properties`, and what C# sets at run time). Names are the properties' display
// names or references.
using PropertyOverrides = std::vector<std::pair<std::string, std::array<float, 4>>>;
PropertyOverrides parseOverrides(const char* text);
std::string formatOverrides(const PropertyOverrides& values);
// Sets (or adds) one value.
void setOverride(PropertyOverrides& values, const std::string& name, std::array<float, 4> value);

// ------------------------------------------------------------------------------------ spawning

// What game code sends to an effect (VisualEffects.SendEvent in C#): starts / stops Spawn
// contexts that listen to `name`, and spawns into Initialize contexts fed by an Event of that
// name. The attributes are the spawned particles' source attributes.
struct EffectEvent {
    std::string name;
    uint32_t count = 0;            // direct events: particles to spawn (0 = the Event context's count)
    bool hasPosition = false;
    WorldPosition position;        // world space
    std::array<float, 4> color{1, 1, 1, 1};
    Vec3 velocity;
};

// The CPU half of a Spawn context: how many particles it spawns this frame.
class Spawner {
public:
    void reset();
    void start();  // (re)starts the loops
    void stop();   // spawning stops (living particles go on)
    bool active() const { return active_; }
    bool finished() const { return finished_; }

    // dt: seconds (play rate applied). values: the effect's property values (one float4 each).
    // moved: meters the effect moved (Per Distance). Returns how many particles to spawn.
    uint32_t step(const SpawnContext& context, float dt, const std::vector<std::array<float, 4>>& values, float moved, uint32_t seed);

private:
    bool active_ = false;
    bool finished_ = false;
    float time_ = 0.0f;       // seconds into the current loop (negative: delay)
    int32_t loop_ = 0;
    float accumulator_ = 0.0f;
    float variableRate_ = 0.0f, variableTimer_ = 0.0f;
    std::vector<int32_t> bursts_;  // per block: bursts already done in this loop
    uint32_t random_ = 1;
};

float effectValue(const EffectValue& v, const std::vector<std::array<float, 4>>& values, int component = 0);

// The property values of an instance: the effect's defaults (colors to linear), then overrides.
void effectPropertyValues(const CompiledEffect& effect, const PropertyOverrides& overrides, std::vector<std::array<float, 4>>& out);

}  // namespace me::vfx

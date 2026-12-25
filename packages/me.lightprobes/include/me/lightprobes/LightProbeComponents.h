#pragma once
// Light probes as components (package me.lightprobes; docs/design/light-probes.md). A LightProbeVolume is a box of probes
// placed and turned by its entity's Transform; its light is baked in the editor into a .lightprobes file and moves with the
// entity: a prefab brings its own. LightProbes are single probes placed by hand: a volume bakes only around those in its
// box when it is told to. Dedicated servers know the components but load no light.
#include <cstdint>

#include "me/core/Export.h"
#include "me/core/Types.h"

namespace me {

class ComponentRegistry;

/// Where in its box a volume has probes.
enum class ProbePlacement : uint32_t {
    Grid = 0,    ///< everywhere
    Points = 1,  ///< near the LightProbe entities in the box
};

/// What the bake of a volume sees.
enum class ProbeScope : uint32_t {
    World = 0,   ///< everything around it
    /// Only what lies entirely in its box, with what the sky and the sun do kept apart: a prefab that can be placed and turned
    /// anywhere. There it takes the light of the day, and that of the LightProbeField around it.
    Prefab = 1,
};

struct LightProbeVolume {
    uint64_t data = 0;               // .lightprobes: the baked light (0: not baked yet)
    Vec3 size{10.0f, 4.0f, 10.0f};   // m, in the entity's axes, not scaled
    Vec3 center;                     // of the box, from the entity
    float spacing = 1.0f;            // m between probes, where they are closest
    float widest = 8.0f;             // m between them where nothing is near (at most; up to `spacing`: as close everywhere)
    uint32_t placement = 0;          // ProbePlacement
    float intensity = 1.0f;          // the light times this
    float blendDistance = 0.5f;      // m at the sides of the box over which it gives way to other volumes and the sky
    int32_t priority = 0;            // where volumes overlap the higher one counts; the same: the one with closer probes
    uint32_t followDay = 0;          // 1: the light follows the sky and the sun as they change (baked with what it needs for that)
    float loadDistance = 200.0f;     // m from the camera up to which its light is loaded and shown; 0: everywhere
    uint32_t scope = 0;              // ProbeScope
};

/// A probe placed by hand, for volumes with ProbePlacement::Points: baked with the volume whose box it stands in.
struct LightProbe {
    float range = 2.0f;  // m around it that get light from the bake
};

/// How much of the light a LightProbeField works out.
enum class ProbeFieldQuality : uint32_t {
    Auto = 0,  ///< Full on a card that traces rays in hardware, else Sky
    Full = 1,  ///< the sky, the sun and lamps, with what surfaces reflect of them
    Sky = 2,   ///< how much of the sky every place sees, with few rays
};

/// Light probes around the cameras, worked out while the game runs: for worlds that are generated, dug and built in
/// (docs/design/generated-light.md). One in the world is enough, on any entity; its place does not matter.
struct LightProbeField {
    float spacing = 2.0f;     // m between probes
    float range = 64.0f;      // m around a camera on the ground
    float height = 32.0f;     // m above and below it
    float reach = 16.0f;      // m around a change of the world that are worked out again
    uint32_t quality = 0;     // ProbeFieldQuality
    uint32_t samples = 64;    // rays per probe and kind of light
    uint32_t bounces = 4;
    uint32_t suns = 12;       // places of the sun kept per probe once it moves; 0: the sun's light is not reflected then
    float gpuTime = 1.5f;     // ms of a frame while there is something to do, about
    float intensity = 1.0f;   // the light times this
    int32_t priority = -1;    // as LightProbeVolume::priority: below volumes baked in the editor
};

inline constexpr const char* kLightProbeFieldName = "MultiEngine.LightProbeField";
inline constexpr const char* kLightProbeVolumeName = "MultiEngine.LightProbeVolume";
inline constexpr const char* kLightProbeName = "MultiEngine.LightProbe";

ME_EXPORT void registerLightProbeComponents(ComponentRegistry& registry);

}  // namespace me

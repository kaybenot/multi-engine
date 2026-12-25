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
};

/// A probe placed by hand, for volumes with ProbePlacement::Points: baked with the volume whose box it stands in.
struct LightProbe {
    float range = 2.0f;  // m around it that get light from the bake
};

inline constexpr const char* kLightProbeVolumeName = "MultiEngine.LightProbeVolume";
inline constexpr const char* kLightProbeName = "MultiEngine.LightProbe";

ME_EXPORT void registerLightProbeComponents(ComponentRegistry& registry);

}  // namespace me

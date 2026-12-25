#pragma once
// The component of package me.lightmaps: which baked light a scene shows.
#include <cstdint>

namespace me {
class ComponentRegistry;

/// The baked light of a scene (a .lightmap file the editor's Lightmaps window makes), on any entity of it. A scene loaded
/// beside others brings its own. With `next` and `blend` the light goes over into another bake of the same place: day and
/// night, the power switched off.
struct Lightmaps {
    uint64_t data = 0;        // .lightmap
    uint64_t next = 0;        // another .lightmap; 0: none
    float blend = 0.0f;       // 0 = all of `data`, 1 = all of `next`
    float strength = 1.0f;    // times the light of both
    float memoryMB = 256.0f;  // graphics memory for pages; what does not fit is shown from its small version (the largest of all counts)
    float fade = 0.5f;        // seconds a page that has just loaded takes to replace its small version
};

inline constexpr const char* kLightmapsName = "MultiEngine.Lightmaps";
void registerLightmapComponents(ComponentRegistry& registry);

}  // namespace me

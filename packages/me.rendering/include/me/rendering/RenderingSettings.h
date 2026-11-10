#pragma once
// Project Settings > Rendering (ProjectSettings/Rendering.json).
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace me {

// How the renderer lights the scene. Only clustered forward exists today; the setting is there
// so other paths (plain forward, deferred) can be added without changing projects.
enum class RenderPath : uint8_t { ClusteredForward };

// How shadow maps are filtered. Every mode samples depth maps with a comparison sampler, so the
// shadow pass stays depth-only (moment-based filters like VSM/EVSM would be a new value here).
//   HardwarePCF  the GPU compares and bilinearly filters 2x2 texels per tap; pcfKernel taps
//                widen it (1 tap, or 3x3 / 5x5 / 7x7 texels with 4 / 9 / 16 taps)
//   PCSS         percentage-closer soft shadows for the main light: sharp at contact, softer
//                farther from the caster (blocker search + variable PCF). Local lights use PCF.
enum class ShadowFilter : uint8_t { HardwarePCF, PCSS };
enum class ShadowPrecision : uint8_t { Depth16, Depth32 };

struct ShadowSettings {
    bool enabled = true;
    ShadowFilter filter = ShadowFilter::HardwarePCF;
    uint32_t pcfKernel = 3;              // 1, 3, 5 or 7 texels
    ShadowPrecision precision = ShadowPrecision::Depth32;
    // main light (the first DirectionalLight): cascaded shadow maps, one texture array layer each
    uint32_t cascadeCount = 4;           // 1..4
    uint32_t cascadeResolution = 2048;   // texels per side of one cascade
    float distance = 150.0f;             // m from the camera; no sun shadows beyond
    float cascadeSplit = 0.75f;          // 0 = even splits, 1 = logarithmic (more detail near the camera)
    float fadeRange = 0.1f;              // fraction of `distance` over which shadows fade out
    float depthBias = 1.0f;              // casters pushed away from the light, in shadow-map texels
    float normalBias = 1.5f;             // receivers moved along their normal, in shadow-map texels
    float sunAngle = 2.0f;               // PCSS: apparent size of the sun in degrees (softness; the real sun ~0.5)
    // point / spot / area lights: one atlas (spot = 1 tile, point and area = 6 tiles, a cube)
    uint32_t atlasSize = 4096;           // texels per side
    uint32_t maxLocalShadows = 16;       // shadow-casting local lights per view (the most visible win)
    bool cacheLocalShadows = true;       // re-render a light's tiles only when something in its range changed

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// One entry of Project Settings > Rendering > Renderer Features: extra passes a render pipeline
// runs at an injection point (me.render.universal: RendererFeature.h). Types come from packages
// (C++) and from game code (C#, classes deriving from MultiEngine.Rendering.RendererFeature).
struct RendererFeatureEntry {
    std::string type;          // "FullScreenPass", "RenderObjects", "MyGame.Outline", ...
    std::string name;          // shown in the list (several entries may share a type)
    bool enabled = true;
    std::string injection;     // injection point ("beforeOpaque", "afterTransparent", ...); "" = the type's default
    nlohmann::json settings = nlohmann::json::object();  // the type's own fields

    bool operator==(const RendererFeatureEntry&) const = default;
};

struct RenderingSettings {
    static constexpr const char* kSection = "Rendering";
    float fieldOfView = 60.0f;           // degrees (vertical)
    float clearColor[3] = {0.11f, 0.12f, 0.14f};
    RenderPath renderPath = RenderPath::ClusteredForward;
    uint32_t maxLights = 4096;           // point / spot / area lights drawn per frame (nearest first)
    ShadowSettings shadows;
    std::vector<RendererFeatureEntry> features;  // in the order they run at the same injection point

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

const char* renderPathName(RenderPath path);        // "clusteredForward" (as saved)
const char* shadowFilterName(ShadowFilter filter);  // "hardwarePCF" / "pcss" (as saved)

}  // namespace me

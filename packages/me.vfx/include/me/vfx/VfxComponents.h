#pragma once
// Visual effects as components (package me.vfx). A VisualEffect plays a VFX Graph (.vfx) at
// its entity's Transform. Effects are visuals: only clients (and the editor's views) simulate
// and draw them; the server replicates the component, so turning an effect on or off, starting
// it again or changing an exposed property on the server shows on every client.
//
// The effect starts (event "OnPlay") when it appears, when `restart` changes and when the
// Stopped flag is cleared; setting Stopped sends "OnStop" (spawning ends, particles live on).
// Other events and one-shot effects come from C# (VisualEffects.SendEvent / PlayOneShot).
#include <cstdint>


namespace me {

class ComponentRegistry;

enum VisualEffectFlags : uint32_t {
    kVfxStopped = 1u << 0,  // spawning stopped ("OnStop"); clear it to play again ("OnPlay")
    kVfxPaused = 1u << 1,   // the simulation is frozen
};

struct VisualEffect {
    uint64_t asset = 0;      // AssetId of a .vfx
    uint32_t flags = 0;      // VisualEffectFlags
    float playRate = 1.0f;   // simulation speed (0.5 = slow motion)
    uint32_t seed = 0;       // 0: a new random seed every play; else the same particles every time
    uint32_t restart = 0;    // change it (e.g. +1) to play the effect again from the start
    char properties[64] = {};  // exposed property values: "Rate=40;Color=1,0.5,0.2,1" (vfx::parseOverrides)
};

inline constexpr const char* kVisualEffectName = "MultiEngine.VisualEffect";

void registerVfxComponents(ComponentRegistry& registry);

}  // namespace me

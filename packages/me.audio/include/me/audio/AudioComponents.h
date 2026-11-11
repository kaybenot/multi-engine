#pragma once
// Components of package me.audio. C# mirrors them (MultiEngine.AudioEmitter, MultiEngine.AudioListener)
// with the same name and memory layout.
#include <cstdint>

#include "me/world/ComponentRegistry.h"

namespace me {

// Plays an audio event (a .audioevent of the project's Audio/ folder) at the entity, following it
// while it moves. Put it in a scene or set it on the server (Audio.Play in C#): it replicates like any
// component, and every client plays the sound itself. The server never plays anything.
struct AudioEmitter {
    uint64_t event = 0;     // AssetId of the .audioevent (0 = nothing)
    float volume = 1.0f;    // multiplies the event's volume (linear, 1 = as designed)
    float pitch = 1.0f;     // multiplies the event's pitch (2 = an octave up)
    uint32_t flags = 1;     // AudioEmitterFlags (default: kAudioEmitterPlayOnStart)
    uint32_t sequence = 0;  // bumped by Audio.Play: plays the event (again)
};

enum AudioEmitterFlags : uint32_t {
    kAudioEmitterPlayOnStart = 1u << 0,     // plays as soon as a client has the entity
    kAudioEmitterStopped = 1u << 1,         // set by Audio.Stop: nothing plays until the next Audio.Play
    kAudioEmitterFinishOnDestroy = 1u << 2, // when the entity goes away, its sounds play to their end
                                            // (default: they fade out)
};

// Where the player hears from: put it on the camera entity. With several, the highest priority
// wins (ties: the oldest entity). Without any, the client hears from its highest-priority Camera.
// Client-side, like cameras: never replicated.
struct AudioListener {
    int32_t priority = 0;
};

inline constexpr const char* kAudioEmitterName = "MultiEngine.AudioEmitter";
inline constexpr const char* kAudioListenerName = "MultiEngine.AudioListener";

void registerAudioComponents(ComponentRegistry& registry);

}  // namespace me

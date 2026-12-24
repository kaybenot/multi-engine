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
    // The server's time (seconds, WorldHost::hostTime()) the emitter was last played at: set by the server when
    // the emitter appears and whenever `sequence` changes. A client that gets the entity later knows how old
    // the sound is: a loop plays, a one-shot plays only what is left of it (nothing, once it is over).
    // 0 = not stamped (a client's local entity): it plays from its start.
    float playedAt = 0.0f;
};

enum AudioEmitterFlags : uint32_t {
    kAudioEmitterPlayOnStart = 1u << 0,     // plays as soon as a client has the entity
    kAudioEmitterStopped = 1u << 1,         // set by Audio.Stop: nothing plays until the next Audio.Play
    kAudioEmitterFinishOnDestroy = 1u << 2, // when the entity goes away, its sounds play to their end
                                            // (default: they fade out)
    kAudioEmitterBakeReflections = 1u << 3, // the entity never moves: the volumes of AcousticProbes around it are baked
                                            // with the reflections its sounds have of their own (AudioEventDesc::reflections),
                                            // so none are traced where the listener is in one of them. For the editor's
                                            // Bake: in a game every sound that plays at a baked place uses them.
};

// Values of the parameters of an entity's emitter event ("Speed", "Intensity"): set them on the
// server with Audio.SetParameter (they replicate: names reliably, values unreliably) or on a client for
// local entities. Eight slots; a slot is a name (parameterHash) and its value. Like AnimationParameters.
struct AudioParameters {
    uint32_t name0 = 0, name1 = 0, name2 = 0, name3 = 0, name4 = 0, name5 = 0, name6 = 0, name7 = 0;
    float value0 = 0, value1 = 0, value2 = 0, value3 = 0, value4 = 0, value5 = 0, value6 = 0, value7 = 0;

    static constexpr int kSlots = 8;
    const uint32_t* names() const { return &name0; }
    const float* values() const { return &value0; }
    // The slot of a parameter (by hash), or -1.
    int find(uint32_t hash) const {
        for (int i = 0; i < kSlots; ++i)
            if (hash && names()[i] == hash) return i;
        return -1;
    }
};

// Where the player hears from: put it on the camera entity. With several, the highest priority
// wins (ties: the oldest entity). Without any, the client hears from its highest-priority Camera.
// Client-side, like cameras: never replicated.
struct AudioListener {
    int32_t priority = 0;
};

// Something sound meets: a wall, a floor, a rock, a door. By default a box at the entity (its Transform's
// position and rotation, moved by `center`) of `size` meters times the Transform's scale, of a material
// (acousticMaterial(): 0 Generic, 1 Brick, 2 Concrete, 3 Ceramic, 4 Gravel, 5 Carpet, 6 Glass,
// 7 Plaster, 8 Wood, 9 Metal, 10 Rock). With a spatializer that simulates acoustics (Steam Audio)
// sounds behind it are muffled (occlusion), some of them get through (transmission, by material),
// and closed spaces get their reverb. It replicates (a door that opens on the server opens for the
// sound too).
struct AcousticGeometry {
    Vec3 size{1.0f, 1.0f, 1.0f};
    uint32_t material = 0;
    Vec3 center{0.0f, 0.0f, 0.0f};  // the box's center in the entity's space, before scale: {0, h/2, 0} for a
                                    // wall or a door whose model stands on its origin (Modeler shapes, imported models)
    // AcousticShape. Mesh: the triangles of a model at the entity's Transform: its collision mesh (Library/Imported/
    // <id>.col, what a Mesh collider collides with), else its render mesh (readAcousticTriangles()): buildings,
    // rocks, anything a box does not describe.
    // Terrain: the entity's terrain (its height field, thinned to what sound needs).
    uint32_t shape = 0;
    uint64_t mesh = 0;  // Mesh: AssetId of the model (0 = the entity's Model)
};

enum class AcousticShape : uint32_t { Box = 0, Mesh = 1, Terrain = 2 };

// A volume of baked acoustics: probes over the floors inside a box (the entity's Transform, moved by `center`, of
// `size` meters times the scale), `spacing` meters apart and `height` above the floor. The editor bakes them from
// the AcousticGeometry around (the inspector's Bake) into `data`, a .acoustics file in Audio/Acoustics/. Where the
// listener is inside the volume, the room's reverb comes from the probes (no ray tracing at run time, and none of
// the geometry has to be loaded) and, with pathing, sounds behind walls reach the listener around corners and
// through doors. Needs a spatializer that bakes (Steam Audio). Static: bake again after the level changed.
// A volume larger than `tileSize` is baked in tiles (me/audio/AcousticTiles.h), and a client only has the tiles within
// `loadDistance` of its listener in memory: one volume can cover a whole streaming map. The component is always
// relevant (it belongs to the map's global part, not to the cell its center is in), so the volume is known everywhere.
// Entities with an AcousticProbe inside the volume add probes placed by hand. With kAcousticProbesNavigation the probes
// are only where characters can walk (the scene's baked navigation mesh, package me.navigation).
struct AcousticProbes {
    Vec3 size{20.0f, 4.0f, 20.0f};
    float spacing = 2.0f;           // meters between probes
    Vec3 center{0.0f, 2.0f, 0.0f};  // the box's center in the entity's space, before scale
    float height = 1.5f;            // probes this far above the floor (the listener's ears)
    uint32_t flags = 3;             // AcousticProbeFlags
    float pathRange = 100.0f;       // pathing: the longest path baked between two probes (meters)
    uint64_t data = 0;              // AssetId of the baked .acoustics file (0: not baked yet)
    float tileSize = 64.0f;         // baked in tiles of at most this many meters (0: in one piece)
    float tileOverlap = 16.0f;      // how far a tile reaches into its neighbours: paths across the border
    float loadDistance = 64.0f;     // tiles (or the whole piece) nearer than this to the listener are loaded (0: always)
};

enum AcousticProbeFlags : uint32_t {
    kAcousticProbesReverb = 1u << 0,   // the room's reverb at every probe
    kAcousticProbesPathing = 1u << 1,  // paths between the probes (sound around corners)
    kAcousticProbesByHand = 1u << 2,   // no probes on the floors: only those placed by hand (AcousticProbe)
    kAcousticProbesNavigation = 1u << 3,  // on the navigation mesh instead of on every floor (AcousticGround.h); not with ByHand
};

// A probe placed by hand, at the entity's position: baked with the AcousticProbes volumes it is inside of. For places
// where a grid over the floors does not do (a window, a balcony, the middle of a high hall) and for rooms that need no
// more than one or two probes. Only the editor's Bake reads it: never replicated.
struct AcousticProbe {
    float radius = 5.0f;  // the probe is used where the listener (for paths also the sound) is nearer than this (meters)
};

// The music clock of a playing event, emitted into the client world's EventBus every frame (C#: AudioBeat,
// AudioBar, AudioMarker, AudioSectionChanged): which sound, where in its music, and when it is mixed (engine
// seconds; heard `latency` seconds later).
struct AudioMusicEvent {
    uint64_t instance = 0;
    int32_t bar = 0;
    int32_t beat = 0;
    double audioTime = 0.0;
    float latency = 0.0f;
    char name[64] = {};  // the marker or section (AudioMarker, AudioSectionChanged)
};
inline constexpr const char* kAudioBeatName = "MultiEngine.AudioBeat";
inline constexpr const char* kAudioBarName = "MultiEngine.AudioBar";
inline constexpr const char* kAudioMarkerName = "MultiEngine.AudioMarker";
inline constexpr const char* kAudioSectionChangedName = "MultiEngine.AudioSectionChanged";

inline constexpr const char* kAudioEmitterName = "MultiEngine.AudioEmitter";
inline constexpr const char* kAudioListenerName = "MultiEngine.AudioListener";
inline constexpr const char* kAudioParametersName = "MultiEngine.AudioParameters";
inline constexpr const char* kAcousticGeometryName = "MultiEngine.AcousticGeometry";
inline constexpr const char* kAcousticProbesName = "MultiEngine.AcousticProbes";
inline constexpr const char* kAcousticProbeName = "MultiEngine.AcousticProbe";

void registerAudioComponents(ComponentRegistry& registry);

}  // namespace me

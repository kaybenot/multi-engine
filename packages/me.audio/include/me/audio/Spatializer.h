#pragma once
// How 3D sound is rendered: an interface another package implements (me.audio.steamaudio: Steam
// Audio's HRTF binaural rendering, air absorption, ...) and registers with setSpatializer().
// Without one, me.audio uses its built-in panner (equal-power
// stereo panning + distance attenuation).
//
// Every 3D sound that plays gets one SpatialVoice: the audio engine sends the sound's samples
// through it on the audio thread, with the newest positions (SpatialParams) the game thread wrote.
// The voice turns 1 or 2 input channels into stereo.
//
// Acoustics: the audio engine hands the spatializer the geometry sounds meet (AcousticGeometry boxes
// of the world being heard) and the listener every frame; a spatializer that simulates sound
// propagation (Steam Audio) muffles occluded sounds, lets some through walls (transmission) and adds
// the room's reverb from it. Geometry is boxes (AcousticGeometry) and triangle meshes (the collision
// meshes of models, terrain height fields).
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Types.h"

namespace me::audio {

// One block's view of a sound: where it is and how it is heard. World space, meters; the engine's
// axes (+Y up, the listener looks along -Z of its entity).
struct SpatialParams {
    Vec3 source;
    Vec3 sourceForward{0, 0, -1};
    Vec3 listener;
    Vec3 listenerForward{0, 0, -1};
    Vec3 listenerUp{0, 1, 0};
    float distanceGain = 1.0f;  // the event's distance attenuation (distanceGain() in AudioEvent.h)
    float spatialBlend = 1.0f;  // 0 = not spatialized (as recorded) .. 1 = fully 3D
    bool hrtf = true;           // binaural for headphones (false: speaker panning)
    bool airAbsorption = true;
    bool occlusion = true;      // the spatializer may muffle it through the scene's geometry
    bool reverb = true;         // the spatializer may add the room's reverb
};

// A box of acoustic geometry, world space: its center, the half-extent vectors of its three local
// axes (rotation and scale applied), and its material (acousticMaterial()).
struct AcousticBox {
    Vec3 center;
    Vec3 axes[3] = {{0.5f, 0, 0}, {0, 0.5f, 0}, {0, 0, 0.5f}};
    uint32_t material = 0;
};

// A triangle mesh of acoustic geometry, world space: the collision shape of a model or a patch of terrain.
// `id` tells meshes apart and `revision` changes when its triangles do, so a spatializer rebuilds only what
// changed.
struct AcousticMesh {
    uint64_t id = 0;
    uint64_t revision = 0;
    std::vector<Vec3> vertices;
    std::vector<uint32_t> indices;  // three per triangle
    uint32_t material = 0;
};

// Where the world is heard from (the engine's axes: forward = -Z of the listener entity).
struct AcousticListener {
    Vec3 position;
    Vec3 forward{0, 0, -1};
    Vec3 up{0, 1, 0};
};

// How a surface treats sound, per frequency band (low ~400 Hz, mid ~2.5 kHz, high ~15 kHz):
// absorption (0..1 of the energy that hits it), scattering (0 = mirror .. 1 = diffuse), transmission
// (0..1 of the sound that gets through). The presets are Steam Audio's.
struct AcousticMaterial {
    const char* name;  // English, e.g. "Concrete"
    float absorption[3];
    float scattering;
    float transmission[3];
};
uint32_t acousticMaterialCount();
// The preset `index` (out of range: Generic).
const AcousticMaterial& acousticMaterial(uint32_t index);

// Unit vector from the listener to the source in the listener's space (x right, y up, -z ahead);
// straight ahead when they are at the same place.
Vec3 directionInListenerSpace(const SpatialParams& p);

class SpatialVoice {
public:
    virtual ~SpatialVoice() = default;
    // Audio thread. in: `frames` interleaved frames of the voice's input channels; out: `frames`
    // interleaved stereo frames. Called with any frame count (not only the engine's frameSize).
    virtual void process(const SpatialParams& params, const float* in, float* out, uint32_t frames) = 0;
    // Main thread, every frame the sound plays, with the same params the audio thread will get (a
    // spatializer that simulates acoustics sets up its source here).
    virtual void update(const SpatialParams& /*params*/) {}
    // Any thread: the voice still has sound of its own to give (a reverb tail) though its input went
    // silent. The engine keeps the sound alive (silent input) until this is false.
    virtual bool ringing() const { return false; }
    // Any thread: how much the scene's geometry occludes the source now (0 = not at all, 1 = fully), for the
    // built-in Occlusion parameter of events; 0 when the spatializer does not simulate it.
    virtual float occlusion() const { return 0.0f; }
};

struct SpatializerSetup {
    uint32_t sampleRate = 48000;
    uint32_t frameSize = 512;  // the engine's processing block
    // "spatializer" of Audio/audio.project.json (may be null) and the project's Audio/ folder, for
    // files the settings name (e.g. a custom HRTF).
    const nlohmann::json* settings = nullptr;
    std::string audioDir;
};

class Spatializer {
public:
    virtual ~Spatializer() = default;
    virtual const char* name() const = 0;  // "Steam Audio"
    // The id of the spatializer plugin (me/audio/SpatialEffect.h) this spatializer registered for its voices: what
    // the spatializer element of a 3D event plays with. Null: the built-in panner.
    virtual const char* pluginId() const { return nullptr; }
    // When the audio engine starts (main thread). False: not usable (`error` says why); the built-in
    // panner is used instead.
    virtual bool start(const SpatializerSetup& setup, std::string* error) = 0;
    // When the audio engine stops, after every voice is gone.
    virtual void stop() = 0;
    // Main thread, for a 3D sound that starts. inputChannels: 1 or 2. Null: this sound uses the
    // built-in panner.
    virtual std::unique_ptr<SpatialVoice> createVoice(uint32_t inputChannels) = 0;
    // Main thread, when the geometry of the world being heard changes (empty: open air, no walls).
    virtual void setGeometry(const std::vector<AcousticBox>& /*boxes*/) {}
    // The same with triangle meshes (models, terrain). A spatializer that knows only boxes keeps the default.
    virtual void setGeometry(const std::vector<AcousticBox>& boxes, const std::vector<AcousticMesh>& /*meshes*/) { setGeometry(boxes); }
    // Main thread, every frame after the voices' update(): simulations (occlusion, reverb) run here
    // or start on threads of their own.
    virtual void update(const AcousticListener& /*listener*/) {}
    // The reverb all voices share (one effect for the room instead of one per voice): voices feed it inside
    // their process(), and the engine mixes its output once per block (into the bus named "Reverb" of
    // Mixer.json when there is one, else into Master). Audio thread. `out`: `frames` interleaved stereo
    // frames to fill. False: nothing to add (no shared reverb, or silence): `out` is not used.
    virtual bool processReverb(float* /*out*/, uint32_t /*frames*/) { return false; }
    // A line for the editor (Audio Mixer): what the acoustics do now, e.g. "12 boxes, reverb 1.4 s".
    virtual std::string status() const { return {}; }
};

// The active spatializer (null: the built-in panner). Changing it while sounds play stops them all
// (they would keep voices of the old one): call it from the main thread, e.g. in a package's
// constructor / destructor.
void setSpatializer(Spatializer* spatializer);
Spatializer* spatializer();

// The built-in panner's voice (also used when the spatializer gives none).
std::unique_ptr<SpatialVoice> createPannerVoice(uint32_t inputChannels);

}  // namespace me::audio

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
// the room's reverb from it. Geometry is boxes (AcousticGeometry) and triangle meshes (models, terrain height
// fields). Probes baked in the editor (AcousticProbes) give reverb without ray tracing while the game runs and
// paths for sound around corners (setProbes).
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Types.h"

namespace me::audio {

// One block's view of a sound: where it is and how it is heard. World space, meters; the engine's
// axes (+Y up, the listener looks along -Z of its entity).
struct SpatialParams {
    WorldPosition source;
    Vec3 sourceForward{0, 0, -1};
    WorldPosition listener;
    Vec3 listenerForward{0, 0, -1};
    Vec3 listenerUp{0, 1, 0};
    float distanceGain = 1.0f;  // the event's distance attenuation (distanceGain() in AudioEvent.h)
    float spatialBlend = 1.0f;  // 0 = not spatialized (as recorded) .. 1 = fully 3D
    bool hrtf = true;           // binaural for headphones (false: speaker panning)
    bool airAbsorption = true;
    bool occlusion = true;      // the spatializer may muffle it through the scene's geometry
    bool reverb = true;         // the spatializer may add the room's reverb
    // The sound's own reflections: the echoes of the place where it is, on their way to the listener, instead of the
    // reverb of the listener's room (which every sound shares). Their level; 0 = off (the shared reverb).
    float reflections = 0.0f;
    float volume = 1.0f;        // how loud the sound plays before its distance (who gets reflections of its own first)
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
// A preset guessed from a name (of a material, a texture, a model): "Concrete_Wall" -> Concrete, "oak_floor" -> Wood,
// "window" -> Glass, ... Upper / lower case does not matter. 0 (Generic) when no word of it is known.
uint32_t acousticMaterialFromName(std::string_view name);

// ---- Baked acoustics: probes
// Where probes are placed: a box (center and half-extent axes, like AcousticBox) in which probes stand `height` meters
// above the floors found inside it, `spacing` meters apart (the geometry must have those floors).
struct AcousticProbeVolume {
    Vec3 center;
    Vec3 axes[3] = {{10, 0, 0}, {0, 3, 0}, {0, 0, 10}};
    float spacing = 2.0f;
    float height = 1.5f;
};

// A probe placed by hand (the component AcousticProbe): where it stands, and how far from it the listener (or, for
// paths, a sound) still uses it.
struct AcousticProbePoint {
    Vec3 position;
    float radius = 5.0f;
};

// A sound that never moves: its reflections are baked for every probe within `radius` of it.
struct AcousticSoundPoint {
    Vec3 position;
    float radius = 50.0f;
};

// What a bake computes at every probe.
struct AcousticBakeSettings {
    bool reverb = true;    // the room's reverb where the listener is (no ray tracing while the game runs)
    bool pathing = true;   // the paths sound takes between probes: around corners, through doors, along corridors
    int rays = 8192;       // reverb: rays traced from each probe
    int bounces = 16;      // reverb: reflections per ray
    float duration = 1.0f; // reverb: seconds of impulse response kept (convolution reverb); the decay is estimated longer
    int order = 1;         // ambisonic order of the baked responses and paths (1: 4 channels .. 3: 16)
    float pathRange = 100.0f;    // pathing: longest path in meters
    float visibilityRange = 50.0f;  // pathing: probes farther apart than this never see each other
    float soundDuration = 1.0f;  // reflections of AcousticBakeInput::sounds: seconds of echoes kept
    int soundOrder = 1;          // and their ambisonic order (a game that plays with a higher one traces them instead)
    int threads = 0;       // 0: all hardware threads but one
};

struct AcousticBakeInput {
    std::vector<AcousticBox> boxes;
    std::vector<AcousticMesh> meshes;
    AcousticProbeVolume volume;
    bool floorProbes = true;                 // probes on the floors inside the volume
    std::vector<AcousticProbePoint> probes;  // placed by hand: those inside the volume are baked too
    std::vector<AcousticSoundPoint> sounds;  // whose reflections are baked for the probes around them
    AcousticBakeSettings settings;
};

struct AcousticBakeResult {
    bool empty = false;         // it failed because no probe could be placed: no floor and no probe placed by hand inside the volume
    std::vector<uint8_t> data;  // the header below, then the spatializer's own format: what setProbes() takes back
    int probes = 0;
    std::string summary;        // a line for the editor: "212 probes, reverb + pathing, 3.4 MB"
};

// A baked probe file's header, read without the spatializer (the editor shows it). False: not such a file.
struct AcousticProbeInfo {
    uint32_t version = 0;
    bool reverb = false, pathing = false;
    int order = 1;
    int probes = 0;
    int sounds = 0;  // sounds whose reflections are baked
    AcousticProbeVolume volume;
};
bool readAcousticProbeInfo(const std::vector<uint8_t>& data, AcousticProbeInfo& out);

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

    // Bakes probes for a volume of the given geometry (any thread, without start(): it uses a context of its own; it
    // takes seconds to minutes). `progress` gets 0..1 and returns false to cancel. False: not supported, cancelled or
    // failed (`error` says why).
    virtual bool bake(const AcousticBakeInput& /*input*/, AcousticBakeResult& /*out*/, const std::function<bool(float)>& /*progress*/, std::string* error) {
        if (error) *error = "this spatializer does not bake acoustics";
        return false;
    }
    // Main thread: the baked probes of the world being heard (what bake() made, one entry per volume or tile of a volume,
    // me/audio/AcousticTiles.h; empty: none). Called whenever tiles come and go around the listener: an entry that was in
    // the last call (the same pointer) is the same data, so only what is new needs loading.
    // Where the listener is inside a volume baked with reverb, the reverb comes from the probes (no ray tracing);
    // with pathing, sounds reach the listener along the baked paths too (around corners, through doors).
    virtual void setProbes(const std::vector<std::shared_ptr<const std::vector<uint8_t>>>& /*probes*/) {}
};

// The active spatializer (null: the built-in panner). Changing it while sounds play stops them all
// (they would keep voices of the old one): call it from the main thread, e.g. in a package's
// constructor / destructor.
void setSpatializer(Spatializer* spatializer);
Spatializer* spatializer();

// The built-in panner's voice (also used when the spatializer gives none).
std::unique_ptr<SpatialVoice> createPannerVoice(uint32_t inputChannels);

}  // namespace me::audio

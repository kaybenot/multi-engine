#pragma once
// How 3D sound is rendered: an interface another package implements (me.audio.steamaudio: Steam
// Audio's HRTF binaural rendering, air absorption, ...) and registers with setSpatializer(), like a
// spatializer plug-in of FMOD / Unity. Without one, me.audio uses its built-in panner (equal-power
// stereo panning + distance attenuation).
//
// Every 3D sound that plays gets one SpatialVoice: the audio engine sends the sound's samples
// through it on the audio thread, with the newest positions (SpatialParams) the game thread wrote.
// The voice turns 1 or 2 input channels into stereo.
#include <cstdint>
#include <memory>
#include <string>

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
};

// Unit vector from the listener to the source in the listener's space (x right, y up, -z ahead);
// straight ahead when they are at the same place.
Vec3 directionInListenerSpace(const SpatialParams& p);

class SpatialVoice {
public:
    virtual ~SpatialVoice() = default;
    // Audio thread. in: `frames` interleaved frames of the voice's input channels; out: `frames`
    // interleaved stereo frames. Called with any frame count (not only the engine's frameSize).
    virtual void process(const SpatialParams& params, const float* in, float* out, uint32_t frames) = 0;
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
    // When the audio engine starts (main thread). False: not usable (`error` says why); the built-in
    // panner is used instead.
    virtual bool start(const SpatializerSetup& setup, std::string* error) = 0;
    // When the audio engine stops, after every voice is gone.
    virtual void stop() = 0;
    // Main thread, for a 3D sound that starts. inputChannels: 1 or 2. Null: this sound uses the
    // built-in panner.
    virtual std::unique_ptr<SpatialVoice> createVoice(uint32_t inputChannels) = 0;
};

// The active spatializer (null: the built-in panner). Changing it while sounds play stops them all
// (they would keep voices of the old one): call it from the main thread, e.g. in a package's
// constructor / destructor.
void setSpatializer(Spatializer* spatializer);
Spatializer* spatializer();

// The built-in panner's voice (also used when the spatializer gives none).
std::unique_ptr<SpatialVoice> createPannerVoice(uint32_t inputChannels);

}  // namespace me::audio

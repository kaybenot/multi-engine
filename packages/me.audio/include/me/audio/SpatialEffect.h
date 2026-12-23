#pragma once
// The spatializer as an element of an event's effect chain (me/audio/Plugin.h, kPluginSpatial): a plugin around a
// SpatialVoice (me/audio/Spatializer.h). The built-in panner is one ("me.panner"); a package that implements a
// Spatializer registers one more for its voices (me.audio.steamaudio: "me.steamaudio"):
//
//   const PluginInfo kInfo{"com.studio.hrtf", "My HRTF", "Spatial", 1, PluginKind::Effect, kPluginSpatial,
//                          spatialParams(), kSpatialParamCount};
//   registerPlugin({&kInfo, [] { return std::unique_ptr<AudioEffect>(new SpatialVoiceEffect(&makeMyVoice)); }});
//
// Every spatializer element has the same parameters (spatialParams()), so when the engine plays an element with the
// built-in panner instead (the project's budget of spatial voices is used), it keeps its settings.
#include <cstdint>
#include <memory>
#include <vector>

#include "me/audio/Plugin.h"
#include "me/audio/Spatializer.h"

namespace me::audio {

// blend (0..1), hrtf, airAbsorption, occlusion, reverb (toggles), reflections (level)
constexpr int kSpatialParamCount = 6;
const ParamInfo* spatialParams();

class SpatialVoiceEffect : public AudioEffect {
public:
    // `make`: a voice for 1 or 2 input channels (control thread); null or a null voice: the built-in panner.
    explicit SpatialVoiceEffect(std::unique_ptr<SpatialVoice> (*make)(uint32_t channels));
    ~SpatialVoiceEffect() override;
    void prepare(uint32_t sampleRate, uint32_t maxFrames, uint32_t channels) override;
    void reset() override;
    void process(const ProcessContext& context) override;
    bool ringing() const override;
    float readout(int index) const override;  // 0: the voice's occlusion (SpatialVoice::occlusion)
    void spatialUpdate(const SpatialParams& params) override;
    bool processInterleaved(const ProcessContext& context, const float* in, float* out) override;

private:
    std::unique_ptr<SpatialVoice> (*make_)(uint32_t) = nullptr;
    std::unique_ptr<SpatialVoice> voice_;
    uint32_t channels_ = 1;
    std::vector<float> in_, out_;  // interleaved, for the voice
};

}  // namespace me::audio

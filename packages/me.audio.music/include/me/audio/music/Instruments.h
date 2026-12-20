#pragma once
// The instruments of package me.audio.music (instrument plugins, me/audio/Plugin.h): the synthesizer ("me.synth")
// and the sampler ("me.sampler"), and what the editor and tests need of them.
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/audio/Plugin.h"

namespace me::audio {

const PluginInfo& synthInfo();
std::unique_ptr<AudioEffect> makeSynth();
const PluginInfo& samplerInfo();
std::unique_ptr<AudioEffect> makeSampler();

// A zone of the sampler: a sound played over a range of keys and velocities.
struct SamplerZone {
    uint64_t sound = 0;     // AssetId of a sound in Audio/Sources
    int keyLow = 0, keyHigh = 127;
    int rootKey = 60;       // the key the sound plays at its own pitch
    int velocityLow = 1, velocityHigh = 127;
    float tune = 0.0f;      // cents
    float gainDb = 0.0f;
    bool loop = false;      // loops between loopStart and loopEnd (seconds into the sound; end 0 = its end)
    double loopStart = 0.0, loopEnd = 0.0;
    int roundRobin = 0;     // zones with the same group and ranges take turns (0: none)
    int choke = 0;          // a drum kit's choke group: a note of the group stops the others (0: none)
};
// The sampler's state ({"zones": [...], "drumKit": false}): what the editor edits and SFZ / SF2 import makes.
struct SamplerState {
    std::vector<SamplerZone> zones;
    bool drumKit = false;  // every key plays its zone at its own pitch, one shot (no note-off), choke groups

    nlohmann::json toJson() const;
    static SamplerState fromJson(const nlohmann::json& j);
};

}  // namespace me::audio

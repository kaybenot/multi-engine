#pragma once
// Freezing and baking: rendering tracks of an event into one sound that plays instead of them.
//
// Freezing (the editor) renders one track into Library/AudioFreeze and plays the render while nothing it depends
// on changes. Baking (a game build, AudioEventDesc::bake) renders the tracks that sound the same every time into one
// sound of the build, so music made with instruments and effects costs a stream instead of its synthesis.
//
// What a render of tracks contains: their clips and notes with their volume, automation, instruments, effects and
// the modulations that target them, as the timeline plays straight through (no loops, no transitions). What stays
// live around it: the event's chain, volume, fades and 3D, the tracks' sends, mute and layer condition (freezing),
// and every track that is not rendered.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "me/audio/AudioEvent.h"

namespace me::audio {

// Why the event's tracks cannot be baked at all ("" = they can): its pitch is random or modulated.
std::string eventLiveReason(const AudioEventDesc& d);
// Why a track does not sound the same every time, or is tied to other tracks ("" = it can be baked): it reacts to a
// parameter, has random parts, loops without end, sends to a bus, keys or is keyed by a sidechain, is followed... or
// baking it would save nothing (sounds without an instrument or effects).
std::string trackLiveReason(const AudioEventDesc& d, size_t track);
// The tracks AudioEventDesc::bake renders: Auto those without a live reason, Always all that are not muted, Never none.
std::vector<int> tracksToBake(const AudioEventDesc& d);

// The event that renders `tracks` as one stereo sound: the other tracks muted, the event's chain, volume, fades, 3D,
// loops, sections' loops and transitions, and the rendered tracks' sends taken away. Render it 2D with the mixer
// empty (RenderOptions) so that nothing else colours it.
AudioEventDesc stemEvent(const AudioEventDesc& d, const std::vector<int>& tracks);
// A hash of everything a render of `tracks` depends on (the stem's description and the parameter values given):
// a frozen track whose hash changed plays live until it is frozen again.
uint64_t stemHash(const AudioEventDesc& d, const std::vector<int>& tracks, const std::vector<std::pair<std::string, float>>& parameters = {});

// A clip's sound comes out one frame after the clip starts (the interpolation runs one source frame behind), so a
// render that is played as a clip again drops this many frames from its start to sound where it was rendered from.
inline constexpr uint32_t kPlaybackDelayFrames = 1;
// The latency (seconds) to give a frozen or baked track whose render had `latencyFrames` (RenderResult).
inline float renderLatency(uint32_t latencyFrames, uint32_t sampleRate) {
    return static_cast<float>(latencyFrames) / static_cast<float>(sampleRate ? sampleRate : 48000);
}

// A frozen track: `track` keeps its id, name, mute, sends and layer condition and plays `sound` (its render) from 0
// for `seconds`; its instrument, chain, automation, volume and the modulations that target it are dropped (they
// are in the render). `latency`: seconds the render is late (RenderResult::latencyFrames), so that it lines up.
void freezeTrack(AudioEventDesc& d, size_t track, AssetId sound, float seconds, float latency = 0.0f);
// A baked event: `tracks` removed and one audio track ("Baked") added that plays `sound` from 0 for `seconds`.
void replaceWithBaked(AudioEventDesc& d, const std::vector<int>& tracks, AssetId sound, float seconds, float latency = 0.0f);

}  // namespace me::audio

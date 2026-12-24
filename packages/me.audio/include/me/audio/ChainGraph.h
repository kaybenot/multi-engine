#pragma once
// Effect chains as graphs (docs/design/audio-graphs.md). A chain is a list of EffectElement. Without wiring the
// sound goes through the elements one after another, as it always did. An element that is wired (EffectElement::wired)
// takes its input from the elements it names instead, so a chain may split, run branches side by side and mix them:
//
//   {"id": "in",  "plugin": "me.in"}                          the sound the chain gets (a clip, a track, the tracks)
//   {"id": "fx1", "plugin": "me.lowpass", "in": ["in"]}
//   {"id": "fx2", "plugin": "me.room",    "in": ["in"]}
//   {"id": "out", "plugin": "me.out",     "in": ["fx1", {"from": "fx2", "gainDb": -6}]}      what the chain gives
//
// Links into one input are summed. "me.in" and "me.out" do nothing to the sound: they are the graph's ends (and hold
// their place on the canvas). "in" names the chain's input also without a "me.in" element; without a "me.out" the graph
// gives the sum of the elements nothing else takes. A wired element without links gets silence.
//
// Elements without wiring before the first wired one come before the graph, the ones after the last wired one after
// it: that is how an instrument, the fader and the spatializer the engine places itself fit around a graph.
#include <string>
#include <string_view>
#include <vector>

#include "me/audio/AudioEvent.h"

namespace me::audio {

inline constexpr const char* kChainInPlugin = "me.in";
inline constexpr const char* kChainOutPlugin = "me.out";
inline constexpr const char* kChainInId = "in";
inline constexpr const char* kChainOutId = "out";

// Whether an element is one of the graph's ends.
bool isChainEnd(const EffectElement& e);
// Whether any element is wired.
bool chainWired(const std::vector<EffectElement>& chain);

// How a chain runs.
struct ChainPlan {
    struct Input {
        int from = -1;  // an element of the chain (its index), -1: what the chain gets
        float gain = 1.0f;
        int link = -1;  // the link of EffectElement::inputs it is (-1: it follows from the order)
    };
    std::vector<int> order;                  // the elements as they are processed (indices into the chain)
    std::vector<std::vector<Input>> inputs;  // per element, by its index in the chain
    std::vector<Input> output;               // what the chain gives
    bool linear = true;  // one after another in the order of the list: no buffers per element are needed
};
// Links that name nothing and links that close a loop are left out.
ChainPlan planChain(const std::vector<EffectElement>& chain);

// Whether the sound of `from` reaches `to` (a link from `to` to `from` would close a loop).
bool chainReaches(const std::vector<EffectElement>& chain, const std::string& from, const std::string& to);
// The chain written as a graph that sounds the same: every element wired, with "me.in" and "me.out", and places on the
// canvas for elements without one. A wired chain only gets what it lacks.
void wireChain(std::vector<EffectElement>& chain);
// A new element with a free id ("fx<n>") at the end of the chain, wired when the chain is; its index.
int addToChain(std::vector<EffectElement>& chain, std::string_view plugin);
// Takes an element out; what took its sound takes its inputs instead, so the rest goes on sounding.
void removeFromChain(std::vector<EffectElement>& chain, const std::string& id);
// Adds a link (false: it is there already, names nothing, or closes a loop) and takes one away.
bool linkChain(std::vector<EffectElement>& chain, const std::string& from, const std::string& to);
bool unlinkChain(std::vector<EffectElement>& chain, const std::string& from, const std::string& to);
// Whether a chain does nothing at all: only the ends, joined.
bool chainPlain(const std::vector<EffectElement>& chain);
// How many effects are in it (its ends and the spatializer are none).
size_t chainEffects(const std::vector<EffectElement>& chain);
// Places the elements left to right by how far they are from the input.
void layoutChain(std::vector<EffectElement>& chain, float columnWidth = 230.0f, float rowHeight = 190.0f);

}  // namespace me::audio

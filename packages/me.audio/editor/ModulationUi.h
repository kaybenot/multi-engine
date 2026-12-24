#pragma once
// The Audio Designer's Modulation tab: an event's modulations (me/audio/Modulation.h) as a list - what each one
// moves, by what, whether it is on, an orphaned one shown as such - and the editor of the selected one: a curve
// against a parameter or in time, an LFO, an envelope, a random value or a follower, each drawn as what it does.
#include <functional>
#include <string>
#include <vector>

#include <imgui.h>

#include "me/audio/AudioEvent.h"

namespace me::editor {
class EditorContext;
}

namespace me::editor::audioui {

struct ModulationContext {
    std::vector<audio::AudioParameterDesc> parameters;  // local and global ones (for curves against parameters)
    std::vector<std::string> buses;                     // what a follower may listen to besides tracks
    // where the preview is (NaN: not playing): its timeline position, and a parameter's value now
    float timeline = 0.0f;
    std::function<float(const std::string& parameter)> parameterValue;
    float timelineLength = 1.0f;  // seconds the time curves span
    float maxDistance = 40.0f;    // the event's (the Distance parameter's range)
};

// The panel; `selected` is the modulation being edited (an index into event.modulations, -1: none). Returns true
// when the event changed.
bool modulationPanel(audio::AudioEventDesc& event, int& selected, const ModulationContext& ctx);

// The editor of one modulation: what it moves, by what, and its curve or knobs.
bool modulationEditor(audio::AudioEventDesc& event, int index, const ModulationContext& ctx);
// The picture of an LFO or an envelope, `size` large, at a place on the screen.
void drawModulation(ImDrawList* dl, const audio::Modulation& m, ImVec2 at, ImVec2 size);
// The short name of a modulation's source ("LFO", "Envelope", "Parameter: Speed"), translated.
std::string modSourceLabel(const audio::Modulation& m);
// A new modulation of `target` by `source`, with a depth (or a curve) that can be heard.
audio::Modulation newModulation(const audio::AudioEventDesc& event, const std::string& target, audio::ModSource source, float timelineLength);

// The menu of what a modulation can move (inside an open menu): the address chosen, or "".
std::string modTargetMenu(const audio::AudioEventDesc& event);
// "Event: Volume", "Steps: Volume", "Steps / EQ: Band 1 Gain" (translated), or "Missing: <address>".
std::string modTargetLabel(const audio::AudioEventDesc& event, const std::string& address);

}  // namespace me::editor::audioui

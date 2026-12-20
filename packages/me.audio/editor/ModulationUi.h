#pragma once
// The Audio Designer's Modulation tab: an event's modulations (me/audio/Modulation.h) as a list - what each one
// moves, by what, whether it is on, an orphaned one shown as such - and the editor of the selected one: a curve
// against a parameter or in time, an LFO, an envelope, a random value or a follower, each drawn as what it does.
#include <functional>
#include <string>
#include <vector>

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

// The menu of what a modulation can move (inside an open menu): the address chosen, or "".
std::string modTargetMenu(const audio::AudioEventDesc& event);
// "Event: Volume", "Steps: Volume", "Steps / EQ: Band 1 Gain" (translated), or "Missing: <address>".
std::string modTargetLabel(const audio::AudioEventDesc& event, const std::string& address);

}  // namespace me::editor::audioui

#pragma once
// Effect chains in the editor, one code for the Audio Designer (a track's or the event's chain) and the Audio Mixer
// (a bus's): the registered plugins (me/audio/Plugin.h) to add by category, a plugin's parameters as controls built
// from its ParamInfo (knobs for numbers, checkboxes for toggles, lists for choices), the chain as a rack of devices
// left to right (drag a device by its title to move it) or as a column of buttons on a mixer strip, bypass, remove,
// a missing plugin shown as such (its settings stay in the file), a live readout (gain reduction).
#include <functional>
#include <string>
#include <vector>

#include "me/audio/AudioEvent.h"
#include "me/audio/Plugin.h"

namespace me::editor::audioui {

struct ChainContext {
    // what may key an element with a sidechain (other buses, other tracks): values stored, labels shown
    std::vector<std::string> sidechainValues;
    std::vector<std::string> sidechainLabels;
    // the live readout of an element (gain reduction in dB), or null
    std::function<float(const std::string& elementId, int index)> readout;
    bool allowSpatial = false;  // an event's chain may hold a spatializer element
};

// A new element of a plugin, with an id not used in `chain` and the plugin's defaults.
audio::EffectElement newElement(const std::vector<audio::EffectElement>& chain, const audio::PluginInfo& info);
// The menu of plugins (inside an open popup or menu): the id chosen, or "".
std::string pluginMenu(bool allowSpatial);
// An element's parameters as controls. Returns true when anything changed.
bool effectControls(audio::EffectElement& e, const audio::PluginInfo& info, const ChainContext& ctx, bool wide);
// The chain as buttons in a column (a mixer strip): click a button for its panel, right-click to move, bypass or
// remove it, "+ Effect" adds one.
bool chainList(const char* id, std::vector<audio::EffectElement>& chain, const ChainContext& ctx, float width);
// The chain as a rack of devices, left to right, each with its title (drag it to move the device), bypass, menu and
// controls; "+" at the end adds one.
bool chainRack(const char* id, std::vector<audio::EffectElement>& chain, const ChainContext& ctx);
// The name of an element: its plugin's name, or "Missing: <plugin id>".
std::string elementName(const audio::EffectElement& e);

}  // namespace me::editor::audioui

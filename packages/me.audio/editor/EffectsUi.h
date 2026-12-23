#pragma once
// Effect chains in the editor, one code for the Audio Designer (a track's or the event's chain) and the Audio Mixer
// (a bus's): the registered plugins (me/audio/Plugin.h) to add by category, a plugin's parameters as controls built
// from its ParamInfo (knobs for numbers, checkboxes for toggles, lists for choices), the chain as a rack of devices
// left to right (drag a device by its title to move it) or as a column of buttons on a mixer strip, bypass, remove,
// a missing plugin shown as such (its settings stay in the file), a live readout (gain reduction).
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "me/audio/AudioEvent.h"
#include "me/audio/Plugin.h"
#include "me/editor/Controls.h"

namespace me::editor::audioui {

struct ChainContext {
    // what may key an element with a sidechain (other buses, other tracks): values stored, labels shown
    std::vector<std::string> sidechainValues;
    std::vector<std::string> sidechainLabels;
    // the live readout of an element (gain reduction in dB), or null
    std::function<float(const std::string& elementId, int index)> readout;
    bool allowSpatial = false;  // an event's chain may hold a spatializer element
    // only values change (a snapshot's view of a bus): no adding, removing, moving or bypassing
    bool valuesOnly = false;
    float sampleRate = 48000.0f;  // for the curves of panels
    // sounds of the project an element may name in its state (the convolution reverb's impulse response):
    // asset id as text, path shown
    std::vector<std::pair<std::string, std::string>> sounds;
    // Opens a sound (its asset id as text) in its editor (the sound graph an instrument plays); unset: it cannot.
    std::function<void(const std::string& id)> openSound;
    // the project's Audio/ folder (importers of instruments write their sounds into Audio/Sources), and the id of a
    // sound file there once the assets know it (it refreshes them first); unset outside the Audio Designer
    std::filesystem::path audioDir;
    std::function<uint64_t(const std::filesystem::path& file)> soundOf;
};

// A panel of its own for a plugin, drawn above (or instead of) the controls made from its parameters: the EQ's
// curve, the compressor's transfer curve, the meters. Returns true when it changed the element. `full`: the
// generic controls are still drawn under it.
using EffectPanel = bool (*)(audio::EffectElement& e, const audio::PluginInfo& info, const ChainContext& ctx, bool& full);
void registerEffectPanel(const char* pluginId, EffectPanel panel);
// Sets an element's parameters to a preset of its plugin (the others to their defaults).
void applyPreset(audio::EffectElement& e, const audio::PluginInfo& info, const audio::PluginPreset& preset);

// A new element of a plugin, with an id not used in `chain` and the plugin's defaults.
audio::EffectElement newElement(const std::vector<audio::EffectElement>& chain, const audio::PluginInfo& info);
// How a parameter's slider or knob goes from its lowest to its highest value.
ui::ValueSpec valueSpec(const audio::ParamInfo& p);
// An element's own panel and its controls: what the graphs show of the selected effect.
bool elementPanel(audio::EffectElement& e, const audio::PluginInfo& info, const ChainContext& ctx, bool wide);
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
// The menu of instrument plugins (inside an open popup or menu): the id chosen, or "".
std::string instrumentMenu();
// An instrument track's instrument as a device: its name (click to change it), presets, and its panel / knobs.
bool instrumentDevice(audio::EffectElement& instrument, const ChainContext& ctx);
// The name of an element: its plugin's name, or "Missing: <plugin id>".
std::string elementName(const audio::EffectElement& e);

}  // namespace me::editor::audioui

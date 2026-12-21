#pragma once
// Widgets the audio editors share: the Audio Event inspector, the Audio Designer window, the mixer.
#include <filesystem>
#include <string>
#include <vector>

#include <imgui.h>

#include "me/audio/AudioEvent.h"

namespace me::editor {
class EditorContext;

namespace audioui {

bool inputText(const char* label, std::string& value);
// A combo of English names (translated): value = index.
bool combo(const char* label, int& value, const char* const* names, int count);
bool isUnder(const std::filesystem::path& path, const std::filesystem::path& folder);
std::filesystem::path uniqueFile(const std::filesystem::path& folder, const std::string& stem, const std::string& extension);

// The bus names of Audio/Mixer.json.
std::vector<std::string> busNames(EditorContext& context);
// The project's sounds as (asset id as text, path): what an effect may name in its state (an impulse response).
std::vector<std::pair<std::string, std::string>> soundChoices(EditorContext& context);
// Presets kept as files of the project: instruments (Audio/Instruments/*.audioinstrument: an instrument element) and
// effect chains (Audio/Presets/*.audiofx). A "Save as" and a list to load, inside the current line; true when
// `element` / `chain` changed.
bool instrumentPresets(EditorContext& context, audio::EffectElement& element);
bool chainPresets(EditorContext& context, std::vector<audio::EffectElement>& chain);
// Local (the event's) and global (audio.project.json) parameters, for pickers.
std::vector<audio::AudioParameterDesc> parametersOf(EditorContext& context, const audio::AudioEventDesc& event);
const audio::AudioParameterDesc* findParameter(const std::vector<audio::AudioParameterDesc>& params, const std::string& name);

// Sounds of an instrument with a playlist; files can be dropped on it. `playSound` previews one.
// Returns true if anything changed.
bool soundsList(EditorContext& context, audio::AudioClip& instrument, void (*playSound)(void*, AssetId), void* user);
// What a clip plays: its sounds, or another event nested in it (AudioClip::event). A combo of the project's events
// (`self`, the event being edited, is not offered) that also takes an event dropped from the content browser.
bool nestedEventField(EditorContext& context, audio::AudioClip& clip, AssetId self);
// An instrument's own settings (not its sounds): timing, volume, pitch, fades, probability, condition.
bool instrumentSettings(EditorContext& context, const audio::AudioEventDesc& event, audio::AudioClip& instrument);
// The event's macros: volume / pitch, bus, 3D, voices, fades.
bool eventMacros(EditorContext& context, audio::AudioEventDesc& event);
// A curve against a parameter: points dragged in a box. `marker`: the parameter's value now (NaN = none).
bool curveEditor(const char* id, audio::AutomationCurve& curve, float xMin, float xMax, float yMin, float yMax, float marker, ImVec2 size);
// The distance attenuation curve of the event.
void rolloffCurve(const audio::AudioEventDesc& event);

}  // namespace audioui
}  // namespace me::editor

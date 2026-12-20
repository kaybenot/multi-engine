// The editor side of package me.audio.music: the sampler's panel (its zones, a drum kit, SFZ and SoundFont import,
// a folder of sounds mapped in one go) in the Audio Designer's instrument device, through me.audio's panel registry.
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <memory>
#include <string>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "EffectsUi.h"
#include "InstrumentImport.h"
#include "NotesUi.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {

using namespace me::audio;
namespace fs = std::filesystem;

namespace {

// A key from a sound's file name ("Piano_C4.wav", "kick-36.wav"), or -1.
int keyFromName(const std::string& stem) {
    for (size_t i = 0; i < stem.size(); ++i) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(stem[i])));
        if (c >= 'a' && c <= 'g' && (i == 0 || !std::isalpha(static_cast<unsigned char>(stem[i - 1])))) {
            size_t j = i + 1;
            if (j < stem.size() && (stem[j] == '#' || stem[j] == 'b')) ++j;
            size_t k = j;
            if (k < stem.size() && stem[k] == '-') ++k;
            if (k < stem.size() && std::isdigit(static_cast<unsigned char>(stem[k]))) {
                const int key = parseKey(stem.substr(i, k - i + 1));
                if (key >= 0) return key;
            }
        }
    }
    return -1;
}

// Files of the project's Audio/ with these extensions.
std::vector<fs::path> filesOf(const fs::path& audioDir, std::initializer_list<const char*> extensions) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(audioDir, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec; it.increment(ec)) {
        std::string ext = pathToUtf8(it->path().extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (const char* e : extensions)
            if (ext == e) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Imported zones into the state: their sounds are files of Audio/Sources now, the assets give their ids.
bool takeZones(SamplerState& state, const std::vector<ImportedZone>& zones, const audioui::ChainContext& ctx) {
    if (!ctx.soundOf) return false;
    state.zones.clear();
    for (const ImportedZone& z : zones) {
        SamplerZone zone = z.zone;
        zone.sound = ctx.soundOf(z.file);
        if (zone.sound) state.zones.push_back(zone);
    }
    return !state.zones.empty();
}

bool samplerPanel(EffectElement& e, const PluginInfo&, const audioui::ChainContext& ctx, bool& full) {
    full = true;  // the knobs (envelope, filter, ...) under the zones
    const float fs = ImGui::GetFontSize();
    SamplerState state = SamplerState::fromJson(e.state);
    bool changed = false;
    if (ImGui::Checkbox(tr("Drum kit"), &state.drumKit)) changed = true;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Each key plays its sound at its own pitch, to its end (note lengths do not matter); a choke group stops the others of the group."));
    // import: SFZ and SoundFont files found in Audio/
    ImGui::SameLine();
    if (ui::button(tr("Import"), ui::Icon::None, tr("An .sfz or .sf2 file of the project's Audio/ folder into the zones (its sounds go to Audio/Sources)")))
        ImGui::OpenPopup("import");
    if (ImGui::BeginPopup("import")) {
        const auto files = ctx.audioDir.empty() ? std::vector<fs::path>{} : filesOf(ctx.audioDir, {".sfz", ".sf2"});
        if (files.empty()) ImGui::TextDisabled("%s", tr("No .sfz or .sf2 files in Audio/ (put one there, with its samples)."));
        for (const fs::path& f : files) {
            const std::string label = pathToUtf8(f.lexically_relative(ctx.audioDir));
            const bool sf2 = pathToUtf8(f.extension()) == ".sf2" || pathToUtf8(f.extension()) == ".SF2";
            const fs::path destination = ctx.audioDir / "Sources" / f.stem();
            if (!sf2) {
                if (ImGui::MenuItem(label.c_str())) {
                    std::vector<ImportedZone> zones;
                    std::string error;
                    if (importSfz(f, destination, zones, &error) && takeZones(state, zones, ctx)) changed = true;
                    else logError("{}", trf("{}: {}", label, error.empty() ? std::string(tr("no zones")) : error));
                }
            } else if (ImGui::BeginMenu(label.c_str())) {  // a SoundFont: one of its presets
                const auto presets = soundFontPresets(f);
                if (presets.empty()) ImGui::TextDisabled("%s", tr("Not a SoundFont 2 file."));
                for (size_t i = 0; i < presets.size(); ++i)
                    if (ImGui::MenuItem(presets[i].c_str())) {
                        std::vector<ImportedZone> zones;
                        std::string error;
                        if (importSoundFont(f, static_cast<int>(i), destination / presets[i].substr(8), zones, &error) && takeZones(state, zones, ctx)) changed = true;
                        else logError("{}", trf("{}: {}", label, error.empty() ? std::string(tr("no zones")) : error));
                    }
                ImGui::EndMenu();
            }
        }
        ImGui::EndPopup();
    }
    // a folder of sounds: a zone each (a drum kit from key 36 up; else by the note in each name)
    ImGui::SameLine();
    if (ui::button(tr("Map a folder"), ui::Icon::None, tr("Every sound of a folder of Audio/Sources becomes a zone"))) ImGui::OpenPopup("folder");
    if (ImGui::BeginPopup("folder")) {
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> folders;  // folder -> (id, path)
        for (const auto& [id, path] : ctx.sounds) {
            const size_t slash = path.find_last_of('/');
            folders[slash == std::string::npos ? std::string(".") : path.substr(0, slash)].emplace_back(id, path);
        }
        if (folders.empty()) ImGui::TextDisabled("%s", tr("No sounds in the project."));
        for (const auto& [folder, sounds] : folders)
            if (ImGui::MenuItem(trf("{} ({})", folder, sounds.size()).c_str())) {
                state.zones.clear();
                int nextKey = 36;
                for (const auto& [id, path] : sounds) {
                    SamplerZone z;
                    z.sound = AssetDatabase::idFromString(id);
                    const std::string stem = fs::path(path).stem().string();
                    const int named = keyFromName(stem);
                    if (state.drumKit) {
                        z.keyLow = z.keyHigh = z.rootKey = std::min(127, nextKey++);
                    } else {
                        z.rootKey = named >= 0 ? named : 60;
                        z.keyLow = z.keyHigh = z.rootKey;
                    }
                    state.zones.push_back(z);
                }
                if (!state.drumKit) {  // pitched: each zone reaches half way to its neighbours
                    std::sort(state.zones.begin(), state.zones.end(), [](const SamplerZone& a, const SamplerZone& b) { return a.rootKey < b.rootKey; });
                    for (size_t i = 0; i < state.zones.size(); ++i) {
                        state.zones[i].keyLow = i == 0 ? 0 : (state.zones[i - 1].rootKey + state.zones[i].rootKey) / 2 + 1;
                        state.zones[i].keyHigh = i + 1 == state.zones.size() ? 127 : (state.zones[i].rootKey + state.zones[i + 1].rootKey) / 2;
                    }
                }
                changed = true;
            }
        ImGui::EndPopup();
    }
    // the zones
    std::string soundLabel;
    auto nameOf = [&](uint64_t sound) {
        const std::string id = AssetDatabase::idToString(sound);
        for (const auto& [sid, path] : ctx.sounds)
            if (sid == id) return fs::path(path).stem().string();
        return sound ? std::string(tr("(missing)")) : std::string(tr("(choose)"));
    };
    int remove = -1;
    const float tableH = std::min(fs * 14.0f, fs * (2.2f + 1.5f * static_cast<float>(state.zones.size())));
    if (ImGui::BeginTable("zones", 9, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV,
                          ImVec2(0, tableH))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Sound"), 0, 3.0f);
        ImGui::TableSetupColumn(state.drumKit ? tr("Key") : tr("Keys"), 0, 2.0f);
        ImGui::TableSetupColumn(tr("Root"), 0, 1.0f);
        ImGui::TableSetupColumn(tr("Velocity"), 0, 1.6f);
        ImGui::TableSetupColumn(tr("Tune"), 0, 1.0f);
        ImGui::TableSetupColumn(tr("Gain"), 0, 1.0f);
        ImGui::TableSetupColumn(tr("Loop"), 0, 0.6f);
        ImGui::TableSetupColumn(state.drumKit ? tr("Choke") : tr("Round robin"), 0, 1.0f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, fs * 1.4f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < state.zones.size(); ++i) {
            SamplerZone& z = state.zones[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##sound", nameOf(z.sound).c_str(), ImGuiComboFlags_HeightLarge)) {
                for (const auto& [id, path] : ctx.sounds)
                    if (ImGui::Selectable(path.c_str(), id == AssetDatabase::idToString(z.sound))) z.sound = AssetDatabase::idFromString(id), changed = true;
                ImGui::EndCombo();
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (state.drumKit) {
                int key = z.keyLow;
                if (ImGui::DragInt("##key", &key, 0.2f, 0, 127, audioui::noteName(key).c_str())) z.keyLow = z.keyHigh = z.rootKey = key, changed = true;
            } else {
                int keys[2] = {z.keyLow, z.keyHigh};
                if (ImGui::DragInt2("##keys", keys, 0.2f, 0, 127)) z.keyLow = std::min(keys[0], keys[1]), z.keyHigh = std::max(keys[0], keys[1]), changed = true;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("{} .. {}", audioui::noteName(z.keyLow), audioui::noteName(z.keyHigh)).c_str());
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::BeginDisabled(state.drumKit);
            changed |= ImGui::DragInt("##root", &z.rootKey, 0.2f, 0, 127, audioui::noteName(z.rootKey).c_str());
            ImGui::EndDisabled();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            int vel[2] = {z.velocityLow, z.velocityHigh};
            if (ImGui::DragInt2("##vel", vel, 0.3f, 1, 127)) z.velocityLow = std::min(vel[0], vel[1]), z.velocityHigh = std::max(vel[0], vel[1]), changed = true;
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##tune", &z.tune, 0.5f, -1200.0f, 1200.0f, "%.0f ct");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##gain", &z.gainDb, 0.1f, -60.0f, 24.0f, "%.1f dB");
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##loop", &z.loop)) changed = true;
            if (z.loop && ImGui::BeginItemTooltip()) {
                ImGui::TextUnformatted(trf("Loop {:.3f} .. {:.3f} s (0 = the end)", z.loopStart, z.loopEnd).c_str());
                ImGui::EndTooltip();
            }
            if (z.loop && ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("loop");
            if (ImGui::BeginPopup("loop")) {
                double range[2] = {z.loopStart, z.loopEnd};
                if (ImGui::InputScalarN(tr("Loop (s)"), ImGuiDataType_Double, range, 2, nullptr, nullptr, "%.4f"))
                    z.loopStart = std::max(0.0, range[0]), z.loopEnd = std::max(0.0, range[1]), changed = true;
                ImGui::EndPopup();
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragInt("##group", state.drumKit ? &z.choke : &z.roundRobin, 0.1f, 0, 64, "%d");
            ImGui::TableNextColumn();
            if (ui::iconButton("remove", ui::Icon::Close, tr("Remove the zone"))) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove >= 0) state.zones.erase(state.zones.begin() + remove), changed = true;
    if (ui::button(tr("+ Zone"))) {
        SamplerZone z;
        if (state.drumKit) {
            int key = 36;
            for (const SamplerZone& o : state.zones) key = std::max(key, o.keyLow + 1);
            z.keyLow = z.keyHigh = z.rootKey = std::min(127, key);
        }
        state.zones.push_back(z);
        changed = true;
    }
    if (state.zones.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", tr("No zones: the sampler is silent. Import an instrument, map a folder of sounds, or add zones."));
    }
    if (changed) e.state = state.toJson();
    return changed;
}

class MusicEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        audioui::registerEffectPanel("me.sampler", &samplerPanel);
    }
    void detach() override { audioui::registerEffectPanel("me.sampler", nullptr); }
};

}  // namespace

std::unique_ptr<EditorPackage> createMusicEditor() { return std::make_unique<MusicEditor>(); }

}  // namespace me::editor

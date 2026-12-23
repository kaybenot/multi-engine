#include "AudioUi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

#include <nlohmann/json.hpp>

#include "me/audio/Bake.h"
#include "me/core/Log.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/Controls.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/runtime/Project.h"

namespace me::editor::audioui {
namespace fs = std::filesystem;
using namespace me::audio;

namespace {
const char* kPlaylists[] = {TR_NOOP("Random"), TR_NOOP("Shuffle"), TR_NOOP("Sequential")};
const char* kRolloffs[] = {TR_NOOP("Inverse (realistic)"), TR_NOOP("Linear (silent at max)"), TR_NOOP("None")};
const char* kStealing[] = {TR_NOOP("Stop the oldest"), TR_NOOP("Do not play")};

// Mixer.json / audio.project.json are read every frame by pickers: parse them again only when they change.
const nlohmann::json& cachedJson(const fs::path& file) {
    struct Entry {
        fs::file_time_type time{};
        bool exists = false;
        nlohmann::json json;
    };
    static std::map<fs::path, Entry> cache;
    std::error_code ec;
    const auto time = fs::last_write_time(file, ec);
    const bool exists = !ec;
    Entry& e = cache[file];
    if (e.exists != exists || e.time != time) {
        e.exists = exists;
        e.time = exists ? time : fs::file_time_type{};
        e.json = nlohmann::json();
        if (exists && !readJsonFile(file, e.json)) e.json = nlohmann::json();
    }
    return e.json;
}
}  // namespace

bool inputText(const char* label, std::string& value) {
    char buf[128];
    std::strncpy(buf, value.c_str(), sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    if (!ImGui::InputText(label, buf, sizeof(buf)) && !ImGui::IsItemDeactivatedAfterEdit()) return false;
    if (value == buf) return false;
    value = buf;
    return true;
}

bool combo(const char* label, int& value, const char* const* names, int count) {
    bool changed = false;
    if (ImGui::BeginCombo(label, tr(names[std::clamp(value, 0, count - 1)]))) {
        for (int i = 0; i < count; ++i)
            if (ImGui::Selectable(tr(names[i]), i == value)) value = i, changed = true;
        ImGui::EndCombo();
    }
    return changed;
}

bool isUnder(const fs::path& path, const fs::path& folder) {
    const auto rel = path.lexically_normal().lexically_relative(folder.lexically_normal());
    return !rel.empty() && *rel.begin() != "..";
}

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + extension);
    for (int i = 1; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + extension);
    return p;
}

std::vector<std::string> busNames(EditorContext& context) {
    const fs::path file = context.project().audioDir() / "Mixer.json";
    const nlohmann::json& j = cachedJson(file);
    const MixerDesc mixer = j.is_object() ? MixerDesc::fromJson(j) : MixerDesc::defaults();
    std::vector<std::string> out;
    for (const BusDesc& b : mixer.buses) out.push_back(b.name);
    return out;
}

std::vector<AudioParameterDesc> parametersOf(EditorContext& context, const AudioEventDesc& event) {
    std::vector<AudioParameterDesc> out = event.parameters;
    const fs::path file = context.project().audioDir() / "audio.project.json";
    if (const nlohmann::json& j = cachedJson(file); j.is_object())
        for (const AudioParameterDesc& g : AudioProjectSettings::fromJson(j).globalParameters)
            if (!findParameter(out, g.name)) out.push_back(g);
    return out;
}

const AudioParameterDesc* findParameter(const std::vector<AudioParameterDesc>& params, const std::string& name) {
    for (const AudioParameterDesc& p : params)
        if (p.name == name) return &p;
    return nullptr;
}

// A sound file dropped from the content browser: onto a row (replaces it) or the list (adds it).
static bool acceptSoundDrop(EditorContext& context, AudioClip& instrument, AudioEventSound* into) {
    if (!ImGui::BeginDragDropTarget()) return false;
    bool changed = false;
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
        AssetId id;
        std::memcpy(&id, p->Data, sizeof(id));
        const AssetInfo* info = context.assets().find(id);
        if (info && info->type == AssetType::Audio) {
            if (into) into->source = id;
            else instrument.sounds.push_back({id, 1.0f});
            changed = true;
        }
    }
    ImGui::EndDragDropTarget();
    return changed;
}

std::vector<std::pair<std::string, std::string>> soundChoices(EditorContext& context) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const AssetInfo* a : context.assets().all())
        if (a->type == AssetType::Audio) out.emplace_back(AssetDatabase::idToString(a->id), a->relative);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    return out;
}

namespace {

std::vector<fs::path> presetFilesIn(const fs::path& dir, const char* extension) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; it != end && !ec; it.increment(ec))
        if (it->path().extension() == extension) out.push_back(it->path());
    std::sort(out.begin(), out.end());
    return out;
}

// "Save as..." with a name, and a list of the files to load; `save` writes `json` to a file, `load` takes one.
bool presetButtons(const char* id, const char* saveLabel, const char* loadLabel, const fs::path& dir, const char* extension,
                   const std::function<nlohmann::json()>& save, const std::function<bool(const nlohmann::json&)>& load) {
    bool changed = false;
    ImGui::PushID(id);
    static std::string name;
    if (ui::button(saveLabel, ui::Icon::None, tr("Keeps these settings as a file of the project, to load in other events"))) {
        name.clear();
        ImGui::OpenPopup("save");
    }
    if (ImGui::BeginPopup("save")) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        inputText(tr("Name"), name);
        ImGui::BeginDisabled(name.empty());
        if (ui::button(tr("Save"))) {
            std::error_code ec;
            fs::create_directories(dir, ec);
            std::string error;
            nlohmann::json j = save();
            if (!writeJsonFile(dir / (name + extension), j, &error)) logError("{}", error);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ui::button(loadLabel)) ImGui::OpenPopup("load");
    if (ImGui::BeginPopup("load")) {
        const auto files = presetFilesIn(dir, extension);
        if (files.empty()) ImGui::TextDisabled("%s", trf("No presets in {} yet.", pathToUtf8(dir.filename())).c_str());
        for (const fs::path& f : files)
            if (ImGui::MenuItem(pathToUtf8(f.stem()).c_str())) {
                nlohmann::json j;
                if (readJsonFile(f, j) && load(j)) changed = true;
                else logError("{}", trf("Cannot read the preset {}", pathToUtf8(f.filename())));
            }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

}  // namespace

bool instrumentPresets(EditorContext& context, EffectElement& element) {
    return presetButtons(
        "instrumentPresets", tr("Save instrument"), tr("Load instrument"), context.project().audioDir() / "Instruments", ".audioinstrument",
        [&] {
            nlohmann::json j = element.toJson();
            j.erase("id");
            j["version"] = 1;
            return j;
        },
        [&](const nlohmann::json& j) {
            EffectElement e = EffectElement::fromJson(j);
            if (e.plugin.empty()) return false;
            e.id = element.id.empty() ? "inst" : element.id;
            element = e;
            return true;
        });
}

bool chainPresets(EditorContext& context, std::vector<EffectElement>& chain) {
    return presetButtons(
        "chainPresets", tr("Save chain"), tr("Load chain"), context.project().audioDir() / "Presets", ".audiofx",
        [&] {
            nlohmann::json list = nlohmann::json::array();
            for (const EffectElement& e : chain) list.push_back(e.toJson());
            return nlohmann::json{{"version", 1}, {"chain", list}};
        },
        [&](const nlohmann::json& j) {
            if (!j.is_object() || !j.contains("chain") || !j["chain"].is_array()) return false;
            chain.clear();
            for (const auto& ej : j["chain"]) chain.push_back(EffectElement::fromJson(ej));
            return true;
        });
}

bool soundsList(EditorContext& context, AudioClip& in, void (*playSound)(void*, AssetId), void* user) {
    AssetDatabase& assets = context.assets();
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < in.sounds.size(); ++i) {
        AudioEventSound& s = in.sounds[i];
        ImGui::PushID(static_cast<int>(i));
        const AssetInfo* info = assets.find(s.source);
        const std::string name = info ? pathToUtf8(info->path.filename()) : s.source ? tr("(sound file missing)") : "-";
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * (in.sounds.size() > 1 ? 0.55f : 0.75f));
        if (ImGui::BeginCombo("##sound", name.c_str())) {
            for (const AssetInfo* a : assets.all())
                if (a->type == AssetType::Audio && ImGui::Selectable(a->relative.c_str(), a->id == s.source)) s.source = a->id, changed = true;
            ImGui::EndCombo();
        }
        changed |= acceptSoundDrop(context, in, &s);
        if (in.sounds.size() > 1 && in.playlist == Playlist::Random) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
            if (ImGui::DragFloat("##weight", &s.weight, 0.05f, 0.0f, 100.0f, "%.2f")) s.weight = std::max(0.0f, s.weight), changed = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Weight: how often this sound is picked compared to the others."));
        }
        ImGui::SameLine();
        if (info && playSound && ui::iconButton("play", ui::Icon::Play, tr("Play this sound"))) playSound(user, info->id);
        ImGui::SameLine();
        if (ui::iconButton("remove", ui::Icon::Close, tr("Remove"))) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) {
        in.sounds.erase(in.sounds.begin() + remove);
        changed = true;
    }
    if (in.sounds.empty()) ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Warn), "%s", tr("No sounds yet: add some, or drag sound files here."));
    if (ui::button(tr("Add sound"))) {
        in.sounds.push_back({});
        changed = true;
    }
    changed |= acceptSoundDrop(context, in, nullptr);
    if (in.sounds.size() > 1) {
        int playlist = static_cast<int>(in.playlist);
        if (combo(tr("Playlist"), playlist, kPlaylists, 3)) in.playlist = static_cast<Playlist>(playlist), changed = true;
    }
    return changed;
}

bool nestedEventField(EditorContext& context, AudioClip& clip, AssetId self) {
    AssetDatabase& assets = context.assets();
    bool changed = false;
    const AssetInfo* info = clip.event ? assets.find(clip.event) : nullptr;
    const std::string name = info ? pathToUtf8(info->path.stem()) : clip.event ? tr("(event missing)") : tr("(none: its sounds)");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.75f);
    if (ImGui::BeginCombo(tr("Nested event"), name.c_str())) {
        if (ImGui::Selectable(tr("(none: its sounds)"), clip.event == 0)) clip.event = 0, changed = true;
        for (const AssetInfo* a : assets.list(AssetType::AudioEvent))
            if (a->id != self && ImGui::Selectable(a->relative.c_str(), a->id == clip.event)) clip.event = a->id, changed = true;
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The clip plays another event instead of sounds: it starts at the clip, ends with the clip's length (none: when that "
                                   "event ends), moves with this event and gets its parameters, volume and pitch."));
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            AssetId id;
            std::memcpy(&id, p->Data, sizeof(id));
            if (const AssetInfo* dropped = assets.find(id); dropped && dropped->type == AssetType::AudioEvent && id != self) {
                clip.event = id;
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }
    return changed;
}

namespace {

// Knobs side by side, as many on a row as fit (each about four lines of text wide); call next() before each.
struct KnobRow {
    float width = 0.0f, used = 0.0f, right = 0.0f;
    bool first = true;
    explicit KnobRow(float knobWidth) : width(knobWidth), right(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x) {}
    void next() {
        if (!first && used + width <= right) {
            ImGui::SameLine(used);
        } else {
            used = ImGui::GetCursorPosX();
        }
        used += width;
        first = false;
    }
};

ui::ValueSpec spec(float min, float max, float def, const char* unit, ui::ValueScale scale = ui::ValueScale::Linear, int decimals = -1) {
    ui::ValueSpec s;
    s.min = min;
    s.max = max;
    s.defaultValue = def;
    s.unit = unit;
    s.scale = scale;
    s.decimals = decimals;
    return s;
}

// A small label over a field that fills its column.
bool labeledDrag(const char* label, const char* id, float* v, float speed, float min, const char* format, const char* tooltip) {
    ImGui::TextDisabled("%s", label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool changed = ui::dragFloat(id, v, speed, min, 3600.0f, format);
    if (tooltip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
    return changed;
}

// The clip's level over its length: the fades with their curves (what the two fade knobs set).
void fadePicture(const AudioClip& in, float soundLength) {
    const float fs = ImGui::GetFontSize();
    const float width = ImGui::GetContentRegionAvail().x, height = fs * 2.2f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + width, p0.y + height), ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Frame));
    const float length = in.length > 0.0f ? in.length : std::max(soundLength, in.fadeIn + in.fadeOut + 0.1f);
    if (length <= 0.0f) return;
    ImVec2 prev;
    const int n = std::max(8, static_cast<int>(width / 2.0f));
    for (int i = 0; i <= n; ++i) {
        const float t = length * static_cast<float>(i) / static_cast<float>(n);
        float g = 1.0f;
        if (in.fadeIn > 0.0f && t < in.fadeIn) g *= fadeGain(in.fadeInCurve, t / in.fadeIn);
        if (in.fadeOut > 0.0f && in.length > 0.0f && t > length - in.fadeOut) g *= fadeGain(in.fadeOutCurve, (length - t) / in.fadeOut);
        const ImVec2 pt(p0.x + width * static_cast<float>(i) / static_cast<float>(n), p0.y + height - 2.0f - g * (height - 4.0f));
        if (i > 0) {
            dl->AddQuadFilled(ImVec2(prev.x, p0.y + height), prev, pt, ImVec2(pt.x, p0.y + height), ui::color(ui::Role::Waveform, 0.25f));
            dl->AddLine(prev, pt, ui::color(ui::Role::Accent), 1.5f);
        }
        prev = pt;
    }
}

}  // namespace

bool instrumentSettings(EditorContext& context, const AudioEventDesc& event, AudioClip& in) {
    bool changed = false;
    const float fs = ImGui::GetFontSize();
    ImGui::SetNextItemWidth(-FLT_MIN);
    changed |= inputText("##clipName", in.name);
    if (in.name.empty() && !ImGui::IsItemActive()) {
        const ImVec2 r = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(r.x + ImGui::GetStyle().FramePadding.x, r.y + ImGui::GetStyle().FramePadding.y), ui::color(ui::Role::TextDim), tr("Clip name (optional)"));
    }

    // ---- where it plays: start, length, offset in three columns; loop and reverse
    ImGui::SeparatorText(tr("Timing"));
    if (ImGui::BeginTable("timing", 3, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn();
        changed |= labeledDrag(tr("Start"), "##start", &in.start, 0.01f, 0.0f, "%.2f s", tr("Where the clip starts on the event's timeline."));
        ImGui::TableNextColumn();
        changed |= labeledDrag(tr("Length"), "##length", &in.length, 0.01f, 0.0f, in.length > 0.0f ? "%.2f s" : tr("whole sound"),
                               tr("How long it may play; 0 = the rest of the sound (a looping one: until the event stops)."));
        ImGui::TableNextColumn();
        changed |= labeledDrag(tr("Offset"), "##offset", &in.offset, 0.001f, 0.0f, "%.3f s",
                               tr("Where in the sound the clip begins (drag the clip's left edge to trim it, Alt + drag to slip its content)."));
        ImGui::EndTable();
    }
    changed |= ImGui::Checkbox(tr("Loop"), &in.loop);
    ImGui::SameLine(0, fs);
    ImGui::BeginDisabled(event.stream);
    changed |= ImGui::Checkbox(tr("Reverse"), &in.reverse);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", event.stream ? tr("Streamed events cannot play backwards.") : tr("The sound plays backwards (the offset counts from its end)."));
    // stretched in time, the pitch kept: by a factor, or fitted to the event's tempo from the recording's
    ImGui::BeginDisabled(event.stream);
    if (ImGui::BeginTable("stretch", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(in.sourceTempo > 0.0f && event.tempo > 0.0f);
        float percent = in.stretch * 100.0f;
        ImGui::TextDisabled("%s", tr("Stretch"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ui::dragFloat("##stretch", &percent, 0.5f, 25.0f, 400.0f, "%.0f %%")) in.stretch = percent / 100.0f, changed = true;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("The sound plays this much longer (200 %) or shorter (50 %) at the same pitch."));
        ImGui::EndDisabled();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", tr("Recorded at"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ui::dragFloat("##sourceTempo", &in.sourceTempo, 0.1f, 0.0f, 400.0f, in.sourceTempo > 0.0f ? "%.1f bpm" : tr("no tempo"))) changed = true;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("The tempo of the recording (a drum loop at 100 bpm): in an event with a tempo the clip is stretched to fit it."));
        ImGui::EndTable();
    }
    ImGui::EndDisabled();

    // ---- level and pitch: knobs
    ImGui::SeparatorText(tr("Level and pitch"));
    KnobRow row(fs * 4.2f);
    row.next();
    changed |= ui::knob(tr("Volume"), &in.volumeDb, spec(-40.0f, 12.0f, 0.0f, "dB", ui::ValueScale::Linear, 1));
    row.next();
    changed |= ui::knob(tr("Vary vol."), &in.volumeRandomDb, spec(0.0f, 12.0f, 0.0f, "dB", ui::ValueScale::Linear, 1));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Each play is up to this much quieter (random)."));
    row.next();
    changed |= ui::knob(tr("Pitch"), &in.pitchSemitones, spec(-24.0f, 24.0f, 0.0f, "st", ui::ValueScale::Linear, 1));
    row.next();
    changed |= ui::knob(tr("Vary pitch"), &in.pitchRandomSemitones, spec(0.0f, 6.0f, 0.0f, "st", ui::ValueScale::Linear, 2));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Each play is up to this much higher or lower (random)."));
    row.next();
    changed |= ui::knob(tr("Chance"), &in.probability, spec(0.0f, 1.0f, 1.0f, "%"));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How likely the clip plays when the playhead reaches it."));

    // ---- fades: a picture of them, a knob and a curve for each
    ImGui::SeparatorText(tr("Fades"));
    fadePicture(in, 0.0f);
    static const char* kCurves[] = {TR_NOOP("Linear"), TR_NOOP("Equal power"), TR_NOOP("Exponential"), TR_NOOP("S-curve")};
    if (ImGui::BeginTable("fades", 2, ImGuiTableFlags_SizingStretchSame)) {
        for (int k = 0; k < 2; ++k) {
            ImGui::TableNextColumn();
            ImGui::PushID(k);
            float& seconds = k == 0 ? in.fadeIn : in.fadeOut;
            FadeCurve& curve = k == 0 ? in.fadeInCurve : in.fadeOutCurve;
            changed |= ui::knob(k == 0 ? tr("Fade in") : tr("Fade out"), &seconds, spec(0.0f, 5.0f, 0.0f, "s", ui::ValueScale::Log));
            if (k == 1 && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Before the clip's end (when it has a length)."));
            int c = static_cast<int>(curve);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (combo("##curve", c, kCurves, 4)) curve = static_cast<FadeCurve>(c), changed = true;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // ---- condition: one line
    ImGui::SeparatorText(tr("Plays when"));
    const auto params = parametersOf(context, event);
    ImGui::SetNextItemWidth(in.conditionParameter.empty() ? -FLT_MIN : ImGui::GetContentRegionAvail().x * 0.45f);
    if (ImGui::BeginCombo("##condition", in.conditionParameter.empty() ? tr("always") : in.conditionParameter.c_str())) {
        if (ImGui::Selectable(tr("always"), in.conditionParameter.empty())) in.conditionParameter.clear(), changed = true;
        for (const AudioParameterDesc& p : params)
            if (ImGui::Selectable(p.name.c_str(), p.name == in.conditionParameter)) {
                if (in.conditionParameter.empty()) in.conditionMin = p.min, in.conditionMax = p.max;
                in.conditionParameter = p.name;
                changed = true;
            }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Plays only if this parameter is in the range when the playhead reaches the clip."));
    if (!in.conditionParameter.empty()) {
        const AudioParameterDesc* p = findParameter(params, in.conditionParameter);
        const float lo = p ? p->min : 0.0f, hi = p ? p->max : 1.0f;
        float range[2] = {in.conditionMin, in.conditionMax};
        ImGui::SameLine();
        ImGui::TextDisabled("%s", tr("is in"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat2("##range", range, (hi - lo) / 200.0f, lo, hi, "%.2f")) {
            in.conditionMin = std::min(range[0], range[1]);
            in.conditionMax = std::max(range[0], range[1]);
            changed = true;
        }
        if (!p) ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Warn), "%s", tr("This parameter does not exist (any more)."));
    }
    return changed;
}

void rolloffCurve(const AudioEventDesc& d) {
    float values[64];
    const float range = std::max(d.maxDistance * 1.25f, d.effectiveCullDistance() * 1.05f);
    for (int i = 0; i < 64; ++i) values[i] = d.gainAt(range * static_cast<float>(i) / 63.0f);
    ImGui::PlotLines("##rolloff", values, 64, 0, trf("0 .. {:.0f} m", range).c_str(), 0.0f, 1.05f, ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 4));
}

bool eventMacros(EditorContext& context, AudioEventDesc& d) {
    bool changed = false;
    ImGui::SeparatorText(tr("Volume and pitch"));
    changed |= ui::sliderFloat(tr("Volume (dB)"), &d.volumeDb, -40.0f, 12.0f, "%.1f", -80.0f, 24.0f);
    changed |= ui::sliderFloat(tr("Random volume (dB)"), &d.volumeRandomDb, 0.0f, 12.0f, "%.1f", 0.0f, 48.0f);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Each play is up to this much quieter: repeated sounds stop sounding mechanical."));
    changed |= ui::sliderFloat(tr("Pitch (semitones)"), &d.pitchSemitones, -24.0f, 24.0f, "%.1f", -48.0f, 48.0f);
    changed |= ui::sliderFloat(tr("Random pitch (semitones)"), &d.pitchRandomSemitones, 0.0f, 6.0f, "%.2f", 0.0f, 24.0f);
    changed |= ImGui::Checkbox(tr("Stream"), &d.stream);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Read the file while it plays (music, long ambiences) instead of decoding it all first."));
    if (!d.stream) {
        bool preload = d.load == LoadPolicy::Preload;
        if (ImGui::Checkbox(tr("Preload"), &preload)) d.load = preload ? LoadPolicy::Preload : LoadPolicy::OnDemand, changed = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Decode its sounds when the audio starts, so the first play does not wait. Off: decoded in the background at the first play."));
        ImGui::SameLine();
        bool skip = d.late == LatePolicy::Skip;
        if (ImGui::Checkbox(tr("Skip when late"), &skip)) d.late = skip ? LatePolicy::Skip : LatePolicy::Offset, changed = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("When its sound is still being decoded as it should start: off = it starts a moment later from where it would be; on = it is not played at all (short sounds that make no sense late)."));
        ImGui::SameLine();
        changed |= ImGui::Checkbox(tr("Lossless in builds"), &d.lossless);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("A game build keeps its sound files as they are instead of compressing them (quiet, pure sounds where a faint hiss would be heard)."));
    }
    const auto buses = busNames(context);
    if (ImGui::BeginCombo(tr("Bus"), d.bus.empty() ? "Master" : d.bus.c_str())) {
        if (ImGui::Selectable("Master", d.bus.empty())) d.bus.clear(), changed = true;
        for (const std::string& b : buses)
            if (ImGui::Selectable(b.c_str(), b == d.bus)) d.bus = b, changed = true;
        ImGui::EndCombo();
    }
    // why a track is not baked (Bake.h's English reasons), in the UI's language
    auto reasonText = [](const std::string& reason) -> std::string {
        static const char* const kReasons[] = {
            TR_NOOP("muted"), TR_NOOP("nothing to play"), TR_NOOP("a layer that follows {}"), TR_NOOP("sends to {}"),
            TR_NOOP("its volume or pitch follows {}"), TR_NOOP("its instrument {} is missing"), TR_NOOP("its effect {} is missing"),
            TR_NOOP("a sidechain keyed by {}"), TR_NOOP("another part listens to it (sidechain, follower)"), TR_NOOP("a clip that plays by chance"),
            TR_NOOP("a clip that follows {}"), TR_NOOP("a clip with random volume or pitch"), TR_NOOP("a clip that picks one of several sounds"),
            TR_NOOP("a clip that loops until the event stops"), TR_NOOP("a clip whose pattern is missing"), TR_NOOP("modulated by a random value"),
            TR_NOOP("modulated by an envelope (it follows the event's release)"), TR_NOOP("modulated by a follower"),
            TR_NOOP("modulated by an LFO with a random phase"), TR_NOOP("modulated by {}"), TR_NOOP("nothing to save: it plays its sounds as they are"),
            TR_NOOP("its pitch is random"), TR_NOOP("its pitch is modulated")};
        for (const char* r : kReasons) {
            const std::string t = r;
            const size_t hole = t.find("{}");
            if (hole == std::string::npos) {
                if (reason == t) return tr(r);
                continue;
            }
            const std::string pre = t.substr(0, hole), post = t.substr(hole + 2);
            if (reason.size() > pre.size() + post.size() && reason.compare(0, pre.size(), pre) == 0 &&
                reason.compare(reason.size() - post.size(), post.size(), post) == 0)
                return trf(r, reason.substr(pre.size(), reason.size() - pre.size() - post.size()));
        }
        return reason;
    };
    {  // what a game build does with it (me/audio/Bake.h)
        const char* modes[3] = {tr("Auto"), tr("Always"), tr("Never")};
        int mode = static_cast<int>(d.bake);
        if (ImGui::Combo(tr("Bake in builds"), &mode, modes, 3)) d.bake = static_cast<BakeMode>(mode), changed = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("A game build renders tracks into one sound, so the game plays a stream instead of computing them. Auto: the tracks that sound the same every time. Always: every track but layers, at the parameters' default values. Never: all live."));
        const std::vector<int> baked = tracksToBake(d);
        if (d.bake != BakeMode::Never && d.tracks.size() > 0) {
            ImGui::TextDisabled("%s", baked.empty() ? tr("Nothing is baked: every track reacts to the game.")
                                                    : trf("{} of {} tracks are baked.", baked.size(), d.tracks.size()).c_str());
            if (ImGui::IsItemHovered()) {
                std::string why;
                if (const std::string e = eventLiveReason(d); !e.empty() && d.bake == BakeMode::Auto) why = trf("The event: {}", reasonText(e));
                for (size_t t = 0; t < d.tracks.size(); ++t) {
                    if (std::find(baked.begin(), baked.end(), static_cast<int>(t)) != baked.end()) continue;
                    if (!why.empty()) why += "\n";
                    why += d.tracks[t].name + ": " + (d.bake == BakeMode::Always ? std::string(tr("a layer, or silent")) : reasonText(trackLiveReason(d, t)));
                }
                if (!why.empty()) ImGui::SetTooltip("%s", why.c_str());
            }
        }
    }

    ImGui::SeparatorText(tr("3D"));
    changed |= ImGui::Checkbox(tr("3D sound"), &d.spatial);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Off: 2D (UI, music): the same everywhere, wherever it is played."));
    if (d.spatial) {
        changed |= ui::sliderFloat(tr("Spatial blend"), &d.spatialBlend, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        changed |= ui::sliderFloat(tr("Min distance (m)"), &d.minDistance, 0.1f, 20.0f, "%.1f", 0.01f, 10000.0f);
        changed |= ui::sliderFloat(tr("Max distance (m)"), &d.maxDistance, 1.0f, 200.0f, "%.1f", d.minDistance, 100000.0f);
        changed |= ui::sliderFloat(tr("Reach (m)"), &d.cullDistance, 0.0f, 400.0f, d.cullDistance > 0.0f ? "%.1f" : "auto", 0.0f, 100000.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", trf("Beyond this the event is not heard and costs nothing: a one-shot does not start, a loop waits. 0 = automatic ({:.0f} m here).",
                                        d.effectiveCullDistance()).c_str());
        int rolloff = static_cast<int>(d.rolloff);
        if (combo(tr("Rolloff"), rolloff, kRolloffs, 3)) d.rolloff = static_cast<Rolloff>(rolloff), changed = true;
        rolloffCurve(d);
        changed |= ImGui::Checkbox(tr("HRTF (headphones)"), &d.hrtf);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Binaural 3D sound with Steam Audio (above, below, behind). Off: plain left/right panning for speakers."));
        ImGui::SameLine();
        changed |= ImGui::Checkbox(tr("Air absorption"), &d.airAbsorption);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Far sounds lose their high frequencies (Steam Audio)."));
        ImGui::SameLine();
        changed |= ImGui::Checkbox(tr("Occlusion"), &d.occlusion);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Walls between the sound and the listener muffle it (Steam Audio, entities with Acoustic Geometry)."));
        ImGui::SameLine();
        changed |= ImGui::Checkbox(tr("Reverb"), &d.reverb);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The reverb of the room the listener is in, from the Acoustic Geometry around it (Steam Audio)."));
        changed |= ui::sliderFloat(tr("Own reflections"), &d.reflections, 0.0f, 2.0f, d.reflections > 0.0f ? "%.2f" : "off", 0.0f, 1000.0f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("The echoes of the place this sound is in, traced from where it is, instead of the reverb of the listener's room: "
                                       "a shot in a canyon, steps in the hall next door. 1 = as simulated, 0 = off. It costs CPU for each sound: the project "
                                       "settings say how many have it at once (Audio, Acoustics)."));
    }

    ImGui::SeparatorText(tr("Voices"));
    changed |= ui::sliderInt(tr("Priority"), &d.priority, 0, 100, "%d", 0, 100);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Who keeps playing when more sounds want to play than the project has voices: the loudest heard win, and 25 points here count as 20 dB. Dialogue and music high, footsteps low."));
    changed |= ui::sliderInt(tr("Max instances"), &d.maxInstances, 0, 32, "%d", 0, 1024);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How many times this event may play at once (per client). 0 = unlimited."));
    if (d.maxInstances > 0) {
        int stealing = static_cast<int>(d.stealing);
        if (combo(tr("When full"), stealing, kStealing, 2)) d.stealing = static_cast<Stealing>(stealing), changed = true;
    }
    changed |= ui::sliderFloat(tr("Cooldown (s)"), &d.cooldown, 0.0f, 2.0f, "%.2f", 0.0f, 600.0f);
    changed |= ui::sliderFloat(tr("Fade in (s)"), &d.fadeIn, 0.0f, 5.0f, "%.2f", 0.0f, 600.0f);
    changed |= ui::sliderFloat(tr("Fade out (s)"), &d.fadeOut, 0.0f, 5.0f, "%.2f", 0.0f, 600.0f);
    return changed;
}

bool curveEditor(const char* id, AutomationCurve& curve, float xMin, float xMax, float yMin, float yMax, float marker, ImVec2 size) {
    ui::CurveRange range;
    range.xMin = xMin;
    range.xMax = xMax;
    range.yMin = yMin;
    range.yMax = yMax;
    return ui::curveEditor(id, curve.points, range, marker, size);
}

}  // namespace me::editor::audioui

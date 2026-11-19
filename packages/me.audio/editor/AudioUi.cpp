#include "AudioUi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

#include <nlohmann/json.hpp>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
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
static bool acceptSoundDrop(EditorContext& context, AudioInstrument& instrument, AudioEventSound* into) {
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

bool soundsList(EditorContext& context, AudioInstrument& in, void (*playSound)(void*, AssetId), void* user) {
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
    if (in.sounds.empty()) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("No sounds yet: add some, or drag sound files here."));
    if (ImGui::Button(tr("Add sound"))) {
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

bool instrumentSettings(EditorContext& context, const AudioEventDesc& event, AudioInstrument& in) {
    bool changed = false;
    changed |= inputText(tr("Name"), in.name);
    changed |= ui::dragFloat(tr("Start (s)"), &in.start, 0.01f, 0.0f, 3600.0f, "%.2f");
    changed |= ui::dragFloat(tr("Length (s)"), &in.length, 0.01f, 0.0f, 3600.0f, in.length > 0.0f ? "%.2f" : "auto");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How long it may play; 0 = the sound's own length (a looping one: until the event stops)."));
    changed |= ImGui::Checkbox(tr("Loop"), &in.loop);
    changed |= ui::sliderFloat(tr("Volume (dB)"), &in.volumeDb, -40.0f, 12.0f, "%.1f", -80.0f, 24.0f);
    changed |= ui::sliderFloat(tr("Random volume (dB)"), &in.volumeRandomDb, 0.0f, 12.0f, "%.1f", 0.0f, 48.0f);
    changed |= ui::sliderFloat(tr("Pitch (semitones)"), &in.pitchSemitones, -24.0f, 24.0f, "%.1f", -48.0f, 48.0f);
    changed |= ui::sliderFloat(tr("Random pitch (semitones)"), &in.pitchRandomSemitones, 0.0f, 6.0f, "%.2f", 0.0f, 24.0f);
    changed |= ui::sliderFloat(tr("Fade in (s)"), &in.fadeIn, 0.0f, 5.0f, "%.2f", 0.0f, 600.0f);
    changed |= ui::sliderFloat(tr("Fade out (s)"), &in.fadeOut, 0.0f, 5.0f, "%.2f", 0.0f, 600.0f);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Before the instrument's end (when it has a length)."));
    float percent = in.probability * 100.0f;
    if (ui::sliderFloat(tr("Probability (%)"), &percent, 0.0f, 100.0f, "%.0f", 0.0f, 100.0f)) in.probability = percent / 100.0f, changed = true;
    // trigger condition
    ImGui::SeparatorText(tr("Condition"));
    const auto params = parametersOf(context, event);
    if (ImGui::BeginCombo(tr("Parameter"), in.conditionParameter.empty() ? tr("(always plays)") : in.conditionParameter.c_str())) {
        if (ImGui::Selectable(tr("(always plays)"), in.conditionParameter.empty())) in.conditionParameter.clear(), changed = true;
        for (const AudioParameterDesc& p : params)
            if (ImGui::Selectable(p.name.c_str(), p.name == in.conditionParameter)) {
                if (in.conditionParameter.empty()) in.conditionMin = p.min, in.conditionMax = p.max;
                in.conditionParameter = p.name;
                changed = true;
            }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Plays only if this parameter is in the range when the playhead reaches the instrument."));
    if (!in.conditionParameter.empty()) {
        const AudioParameterDesc* p = findParameter(params, in.conditionParameter);
        const float lo = p ? p->min : 0.0f, hi = p ? p->max : 1.0f;
        float range[2] = {in.conditionMin, in.conditionMax};
        if (ImGui::DragFloat2(tr("Range"), range, (hi - lo) / 200.0f, lo, hi, "%.2f")) {
            in.conditionMin = std::min(range[0], range[1]);
            in.conditionMax = std::max(range[0], range[1]);
            changed = true;
        }
        if (!p) ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("This parameter does not exist (any more)."));
    }
    return changed;
}

void rolloffCurve(const AudioEventDesc& d) {
    float values[64];
    const float range = d.maxDistance * 1.25f;
    for (int i = 0; i < 64; ++i) values[i] = distanceGain(d.rolloff, range * static_cast<float>(i) / 63.0f, d.minDistance, d.maxDistance);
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
    const auto buses = busNames(context);
    if (ImGui::BeginCombo(tr("Bus"), d.bus.empty() ? "Master" : d.bus.c_str())) {
        if (ImGui::Selectable("Master", d.bus.empty())) d.bus.clear(), changed = true;
        for (const std::string& b : buses)
            if (ImGui::Selectable(b.c_str(), b == d.bus)) d.bus = b, changed = true;
        ImGui::EndCombo();
    }

    ImGui::SeparatorText(tr("3D"));
    changed |= ImGui::Checkbox(tr("3D sound"), &d.spatial);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Off: 2D (UI, music): the same everywhere, wherever it is played."));
    if (d.spatial) {
        changed |= ui::sliderFloat(tr("Spatial blend"), &d.spatialBlend, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        changed |= ui::sliderFloat(tr("Min distance (m)"), &d.minDistance, 0.1f, 20.0f, "%.1f", 0.01f, 10000.0f);
        changed |= ui::sliderFloat(tr("Max distance (m)"), &d.maxDistance, 1.0f, 200.0f, "%.1f", d.minDistance, 100000.0f);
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
    }

    ImGui::SeparatorText(tr("Voices"));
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
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    if (size.x <= 0) size.x = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("##canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    dl->AddRectFilled(p0, p1, ImGui::GetColorU32(ImGuiCol_FrameBg), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame));
    if (xMax <= xMin) xMax = xMin + 1.0f;
    auto toScreen = [&](float x, float y) {
        return ImVec2(p0.x + (x - xMin) / (xMax - xMin) * size.x, p1.y - (std::clamp(y, yMin, yMax) - yMin) / (yMax - yMin) * size.y);
    };
    auto fromScreen = [&](ImVec2 s, float& x, float& y) {
        x = std::clamp(xMin + (s.x - p0.x) / size.x * (xMax - xMin), xMin, xMax);
        y = std::clamp(yMin + (p1.y - s.y) / size.y * (yMax - yMin), yMin, yMax);
    };
    // the zero line (0 dB / 0 semitones)
    if (yMin < 0 && yMax > 0) dl->AddLine(toScreen(xMin, 0), toScreen(xMax, 0), ImGui::GetColorU32(ImGuiCol_Border));
    // the curve
    const ImU32 lineColor = ui::accentColor();
    if (curve.points.empty()) {
        dl->AddLine(toScreen(xMin, 0), toScreen(xMax, 0), lineColor, 2.0f);
    } else {
        ImVec2 prev = toScreen(xMin, curve.points.front().second);
        for (const auto& [x, y] : curve.points) {
            const ImVec2 s = toScreen(x, y);
            dl->AddLine(prev, s, lineColor, 2.0f);
            prev = s;
        }
        dl->AddLine(prev, toScreen(xMax, curve.points.back().second), lineColor, 2.0f);
    }
    if (!std::isnan(marker)) {
        const ImVec2 a = toScreen(marker, yMin), b = toScreen(marker, yMax);
        dl->AddLine(ImVec2(a.x, p0.y), ImVec2(b.x, p1.y), IM_COL32(255, 200, 80, 200), 1.5f);
    }
    // points: drag, right-click to delete, click empty space to add
    bool changed = false;
    static int dragging = -1;
    static ImGuiID dragOwner = 0;
    const ImGuiID self = ImGui::GetItemID();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    int hoveredPoint = -1;
    for (size_t i = 0; i < curve.points.size(); ++i) {
        const ImVec2 s = toScreen(curve.points[i].first, curve.points[i].second);
        const bool near = std::fabs(mouse.x - s.x) < 6 && std::fabs(mouse.y - s.y) < 6;
        if (near && hovered) hoveredPoint = static_cast<int>(i);
        dl->AddCircleFilled(s, near ? 5.5f : 4.0f, near || (dragOwner == self && dragging == static_cast<int>(i)) ? IM_COL32(255, 255, 255, 255) : lineColor);
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hoveredPoint >= 0) {
            dragging = hoveredPoint;
        } else {
            float x, y;
            fromScreen(mouse, x, y);
            curve.points.emplace_back(x, y);
            curve.sort();
            for (size_t i = 0; i < curve.points.size(); ++i)
                if (curve.points[i].first == x && curve.points[i].second == y) dragging = static_cast<int>(i);
            changed = true;
        }
        dragOwner = self;
    }
    if (dragOwner == self && dragging >= 0 && dragging < static_cast<int>(curve.points.size())) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            float x, y;
            fromScreen(mouse, x, y);
            if (x != curve.points[static_cast<size_t>(dragging)].first || y != curve.points[static_cast<size_t>(dragging)].second) {
                curve.points[static_cast<size_t>(dragging)] = {x, y};
                // keep the order without losing the dragged point
                while (dragging > 0 && curve.points[static_cast<size_t>(dragging - 1)].first > x) std::swap(curve.points[static_cast<size_t>(dragging)], curve.points[static_cast<size_t>(dragging - 1)]), --dragging;
                while (dragging + 1 < static_cast<int>(curve.points.size()) && curve.points[static_cast<size_t>(dragging + 1)].first < x)
                    std::swap(curve.points[static_cast<size_t>(dragging)], curve.points[static_cast<size_t>(dragging + 1)]), ++dragging;
                changed = true;
            }
            ImGui::SetTooltip("%.2f -> %.1f", curve.points[static_cast<size_t>(dragging)].first, curve.points[static_cast<size_t>(dragging)].second);
        } else {
            dragging = -1;
            dragOwner = 0;
        }
    }
    if (hovered && hoveredPoint >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        curve.points.erase(curve.points.begin() + hoveredPoint);
        changed = true;
    }
    if (hovered && hoveredPoint < 0 && dragging < 0) ImGui::SetTooltip("%s", tr("Click: add a point. Drag: move it. Right-click a point: delete it."));
    ImGui::PopID();
    return changed;
}

}  // namespace me::editor::audioui

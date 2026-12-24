#include "ModulationUi.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <imgui.h>

#include "me/editor/Colors.h"
#include "me/editor/Controls.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor::audioui {

using namespace me::audio;

namespace {

const char* const kSourceLabels[] = {TR_NOOP("Curve against a parameter"), TR_NOOP("Curve in time"), TR_NOOP("LFO"),
                                     TR_NOOP("Envelope"), TR_NOOP("Random"), TR_NOOP("Follower")};
const char* const kSourceShort[] = {TR_NOOP("Curve"), TR_NOOP("Time"), TR_NOOP("LFO"), TR_NOOP("Envelope"), TR_NOOP("Random"), TR_NOOP("Follower")};
const char* const kSourceHelp[] = {
    TR_NOOP("The value follows a parameter along a curve: a local or global one, or one the engine sets (Distance, Direction, Elevation, Speed, Occlusion)."),
    TR_NOOP("The value follows the event's timeline along a curve (it loops with the loop region)."),
    TR_NOOP("The value swings back and forth: shape, rate (or a division of the tempo), depth."),
    TR_NOOP("Attack, hold, decay, sustain from the event's start; release when the event is released or stopped. At the top the property has its own value; at 0 it is the depth lower."),
    TR_NOOP("A value drawn once when the event starts, within the depth."),
    TR_NOOP("The value follows how loud another track of the event, or a bus, is (ducking, pumping)."),
};
const char* const kShapes[] = {TR_NOOP("Linear"), TR_NOOP("Smooth"), TR_NOOP("Steps")};
const char* const kLfoShapes[] = {TR_NOOP("Sine"), TR_NOOP("Triangle"), TR_NOOP("Square"), TR_NOOP("Saw up"), TR_NOOP("Saw down"), TR_NOOP("Random steps")};
// the parameters the engine sets for positioned events, with their ranges
struct Builtin {
    const char* name;
    float min, max;
    const char* help;
};
const Builtin kBuiltins[] = {
    {"Distance", 0.0f, 40.0f, TR_NOOP("Meters from the listener.")},
    {"Direction", -180.0f, 180.0f, TR_NOOP("Degrees around the listener: 0 ahead, + to the right, -90 left.")},
    {"Elevation", -90.0f, 90.0f, TR_NOOP("Degrees above (+) or below (-) the listener.")},
    {"Speed", 0.0f, 30.0f, TR_NOOP("Meters per second the sound moves.")},
    {"Occlusion", 0.0f, 1.0f, TR_NOOP("How much walls are between the sound and the listener (with a spatializer that simulates it).")},
};

ModUnit unitOfTarget(const AudioEventDesc& event, const std::string& address) {
    return resolveModTarget(event, address).unit;
}

// the range a depth or a curve's values are edited in, per unit
void unitRange(ModUnit unit, float& lo, float& hi) {
    switch (unit) {
        case ModUnit::Decibels: lo = -60.0f, hi = 24.0f; break;
        case ModUnit::Semitones: lo = -24.0f, hi = 24.0f; break;
        case ModUnit::Octaves: lo = -6.0f, hi = 6.0f; break;
        case ModUnit::Range: lo = -1.0f, hi = 1.0f; break;
    }
}

ui::ValueSpec depthSpec(ModUnit unit) {
    ui::ValueSpec s;
    unitRange(unit, s.min, s.max);
    s.defaultValue = 0.0f;
    s.unit = unit == ModUnit::Range ? "%" : modUnitName(unit);
    s.decimals = unit == ModUnit::Range ? -1 : 1;
    return s;
}

ui::ValueSpec secondsSpec(float max, float def) {
    ui::ValueSpec s;
    s.min = 0.0f;
    s.max = max;
    s.defaultValue = def;
    s.scale = ui::ValueScale::Log;
    s.unit = "s";
    return s;
}

std::string paramName(const EffectElement& e, const std::string& id) {
    const PluginFactory* f = findPlugin(e.plugin);
    if (!f) return id;
    const int i = paramIndex(*f->info, id);
    if (i < 0) return id;
    const ParamInfo& p = f->info->params[i];
    std::string s = p.group ? std::string(tr(p.group)) + " " : std::string();
    return s + tr(p.name);
}

std::string elementLabel(const EffectElement& e) {
    const PluginFactory* f = findPlugin(e.plugin);
    return f ? std::string(tr(f->info->name)) : e.plugin;
}

// the parameters of a chain's elements as menu items; the address chosen
std::string chainMenu(const std::vector<EffectElement>& chain, const std::string& prefix) {
    std::string chosen;
    for (const EffectElement& e : chain) {
        const PluginFactory* f = findPlugin(e.plugin);
        if (!f || f->info->paramCount == 0 || (f->info->flags & kPluginHidden)) continue;
        ImGui::PushID(e.id.c_str());
        if (ImGui::BeginMenu(elementLabel(e).c_str())) {
            const char* group = nullptr;
            for (int i = 0; i < f->info->paramCount; ++i) {
                const ParamInfo& p = f->info->params[i];
                if (!p.modulatable) continue;
                if (p.group && (!group || std::strcmp(group, p.group) != 0)) {
                    group = p.group;
                    ImGui::SeparatorText(tr(p.group));
                }
                if (ImGui::MenuItem(tr(p.name))) chosen = prefix + e.id + "." + p.id;
            }
            ImGui::EndMenu();
        }
        ImGui::PopID();
    }
    return chosen;
}

// a small picture of what an LFO or an envelope does
void sourcePictureAt(ImDrawList* dl, const Modulation& m, ImVec2 p0, ImVec2 size) {
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Frame));
    const float mid = p0.y + size.y * 0.5f, amp = size.y * 0.42f;
    ImVec2 prev;
    const int n = std::max(2, static_cast<int>(size.x / 2.0f));
    uint32_t noise = 12345;
    float held = 0.0f;
    int lastCycle = -1;
    for (int i = 0; i <= n; ++i) {
        const float x = static_cast<float>(i) / static_cast<float>(n);
        float y = 0.0f;
        if (m.source == ModSource::Lfo) {
            const double phase = m.phase + 2.0 * x;  // two cycles
            if (static_cast<int>(std::floor(phase)) != lastCycle) {
                lastCycle = static_cast<int>(std::floor(phase));
                noise = noise * 1664525u + 1013904223u;
                held = static_cast<float>(noise >> 8) / static_cast<float>(1 << 24) * 2.0f - 1.0f;
            }
            y = lfoValue(m.lfoShape, phase, held);
            if (!m.bipolar) y = y * 0.5f + 0.5f;
        } else if (m.source == ModSource::Envelope) {
            const float total = std::max(0.05f, m.attack + m.hold + m.decay) * 1.6f + m.release;
            const float t = x * total, releaseAt = std::max(0.05f, m.attack + m.hold + m.decay) * 1.6f;
            y = envelopeValue(m, t, t >= releaseAt ? t - releaseAt : -1.0, envelopeValue(m, releaseAt, -1.0, 0.0f)) * 2.0f - 1.0f;
        }
        const ImVec2 pt(p0.x + x * size.x, mid - y * amp);
        if (i > 0) dl->AddLine(prev, pt, ui::color(ui::Role::Accent), 2.0f);
        prev = pt;
    }
}

void sourcePicture(const Modulation& m, float width) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), size(width, ImGui::GetFontSize() * 3.0f);
    ImGui::Dummy(size);
    sourcePictureAt(ImGui::GetWindowDrawList(), m, p0, size);
}

bool curveEditorFor(Modulation& m, float xMin, float xMax, ModUnit unit, float marker, ImVec2 size) {
    std::vector<std::pair<float, float>> pts;
    for (const ModPoint& p : m.points) pts.emplace_back(p.x, p.y);
    ui::CurveRange range;
    range.xMin = xMin;
    range.xMax = xMax;
    unitRange(unit, range.yMin, range.yMax);
    for (const ModPoint& p : m.points) range.yMin = std::min(range.yMin, p.y), range.yMax = std::max(range.yMax, p.y);
    if (!ui::curveEditor("curve", pts, range, marker, size)) return false;
    m.points.clear();
    for (const auto& [x, y] : pts) m.points.push_back({x, y});
    std::sort(m.points.begin(), m.points.end(), [](const ModPoint& a, const ModPoint& b) { return a.x < b.x; });
    return true;
}

}  // namespace

std::string modTargetLabel(const AudioEventDesc& event, const std::string& address) {
    const ModTarget t = resolveModTarget(event, address);
    switch (t.kind) {
        case ModTargetKind::None: return trf("Missing: {}", address);
        case ModTargetKind::EventVolume: return trf("Event: {}", tr("Volume"));
        case ModTargetKind::EventPitch: return trf("Event: {}", tr("Pitch"));
        case ModTargetKind::TrackVolume: return event.tracks[static_cast<size_t>(t.track)].name + ": " + tr("Volume");
        case ModTargetKind::TrackPitch: return event.tracks[static_cast<size_t>(t.track)].name + ": " + tr("Pitch");
        case ModTargetKind::Param: {
            const std::vector<EffectElement>& chain = t.track < 0 ? event.chain : event.tracks[static_cast<size_t>(t.track)].chain;
            for (const EffectElement& e : chain)
                if (e.id == t.element) {
                    const std::string owner = t.track < 0 ? std::string(tr("Event")) : event.tracks[static_cast<size_t>(t.track)].name;
                    return owner + " / " + elementLabel(e) + ": " + paramName(e, t.param);
                }
            return address;
        }
    }
    return address;
}

std::string modTargetMenu(const AudioEventDesc& event) {
    std::string chosen;
    if (ImGui::BeginMenu(tr("Event"))) {
        if (ImGui::MenuItem(tr("Volume"))) chosen = "event.volume";
        if (ImGui::MenuItem(tr("Pitch"))) chosen = "event.pitch";
        if (!event.chain.empty()) {
            ImGui::Separator();
            const std::string c = chainMenu(event.chain, "");
            if (!c.empty()) chosen = c;
        }
        ImGui::EndMenu();
    }
    for (size_t t = 0; t < event.tracks.size(); ++t) {
        const AudioTrack& track = event.tracks[t];
        ImGui::PushID(static_cast<int>(t));
        if (ImGui::BeginMenu(track.name.c_str())) {
            if (ImGui::MenuItem(tr("Volume"))) chosen = track.id + ".volume";
            if (ImGui::MenuItem(tr("Pitch"))) chosen = track.id + ".pitch";
            if (!track.chain.empty()) {
                ImGui::Separator();
                const std::string c = chainMenu(track.chain, track.id + ".");
                if (!c.empty()) chosen = c;
            }
            ImGui::EndMenu();
        }
        ImGui::PopID();
    }
    return chosen;
}

bool modulationEditor(AudioEventDesc& event, int index, const ModulationContext& ctx) {
    if (index < 0 || index >= static_cast<int>(event.modulations.size())) return false;
    const float fs = ImGui::GetFontSize();
    bool changed = false;
    Modulation& m = event.modulations[static_cast<size_t>(index)];
    const ModUnit unit = unitOfTarget(event, m.target);
    ImGui::PushID(m.id.c_str());
    // what it moves, by what
    const float avail = ImGui::GetContentRegionAvail().x;
    const bool oneRow = avail > fs * 34;  // both lists on one row when there is room
    ImGui::SetNextItemWidth(oneRow ? fs * 16 : std::max(fs * 8, avail - fs * 4));
    if (ImGui::BeginCombo(tr("Moves"), modTargetLabel(event, m.target).c_str(), ImGuiComboFlags_HeightLarge)) {
        const std::string t = modTargetMenu(event);
        if (!t.empty()) m.target = t, changed = true;
        ImGui::EndCombo();
    }
    if (oneRow) ImGui::SameLine();
    int source = static_cast<int>(m.source);
    ImGui::SetNextItemWidth(oneRow ? fs * 12 : std::max(fs * 8, avail - fs * 4));
    if (ImGui::BeginCombo(tr("By"), tr(kSourceLabels[source]))) {
        for (int s = 0; s < 6; ++s) {
            if (ImGui::Selectable(tr(kSourceLabels[s]), s == source)) {
                m.source = static_cast<ModSource>(s);
                if ((m.source == ModSource::Parameter || m.source == ModSource::Time) && m.points.empty()) {
                    float lo = 0, hi = 0;
                    unitRange(unit, lo, hi);
                    m.points = {{0.0f, 0.0f}, {m.source == ModSource::Time ? ctx.timelineLength : 1.0f, lo * 0.5f}};
                }
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(kSourceHelp[s]));
        }
        ImGui::EndCombo();
    }
    ui::hint(tr(kSourceHelp[static_cast<int>(m.source)]));
    ImGui::TextDisabled("%s", trf("Unit of its values: {}", unit == ModUnit::Range ? tr("parts of the knob's range (100% = all of it)") : modUnitName(unit)).c_str());
    const float width = std::max(fs * 16, ImGui::GetContentRegionAvail().x - fs);
    switch (m.source) {
        case ModSource::Parameter: {
            // which parameter: local, global, built-in
            float xMin = 0.0f, xMax = 1.0f;
            for (const AudioParameterDesc& p : ctx.parameters)
                if (p.name == m.parameter) xMin = p.min, xMax = p.max;
            for (const Builtin& b : kBuiltins)
                if (m.parameter == b.name) xMin = b.min, xMax = std::strcmp(b.name, "Distance") == 0 ? ctx.maxDistance : b.max;
            ImGui::SetNextItemWidth(fs * 12);
            if (ImGui::BeginCombo(tr("Parameter"), m.parameter.empty() ? tr("(choose)") : m.parameter.c_str())) {
                for (const AudioParameterDesc& p : ctx.parameters)
                    if (ImGui::Selectable(p.name.c_str(), p.name == m.parameter)) m.parameter = p.name, changed = true;
                ImGui::SeparatorText(tr("Set by the engine (3D events)"));
                for (const Builtin& b : kBuiltins) {
                    if (ImGui::Selectable(tr(b.name), m.parameter == b.name)) m.parameter = b.name, changed = true;
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(b.help));
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            int shape = static_cast<int>(m.shape);
            ImGui::SetNextItemWidth(fs * 7);
            if (ImGui::BeginCombo(tr("Shape"), tr(kShapes[shape]))) {
                for (int s = 0; s < 3; ++s)
                    if (ImGui::Selectable(tr(kShapes[s]), s == shape)) m.shape = static_cast<CurveShape>(s), changed = true;
                ImGui::EndCombo();
            }
            const float now = ctx.parameterValue && !m.parameter.empty() ? ctx.parameterValue(m.parameter) : NAN;
            changed |= curveEditorFor(m, xMin, std::max(xMax, xMin + 1e-3f), unit, now, ImVec2(width, std::max(fs * 7, ImGui::GetContentRegionAvail().y - fs)));
            break;
        }
        case ModSource::Time: {
            int shape = static_cast<int>(m.shape);
            ImGui::SetNextItemWidth(fs * 7);
            if (ImGui::BeginCombo(tr("Shape"), tr(kShapes[shape]))) {
                for (int s = 0; s < 3; ++s)
                    if (ImGui::Selectable(tr(kShapes[s]), s == shape)) m.shape = static_cast<CurveShape>(s), changed = true;
                ImGui::EndCombo();
            }
            float length = ctx.timelineLength;
            for (const ModPoint& p : m.points) length = std::max(length, p.x);
            changed |= curveEditorFor(m, 0.0f, std::max(0.1f, length), unit, ctx.timeline, ImVec2(width, std::max(fs * 7, ImGui::GetContentRegionAvail().y - fs)));
            break;
        }
        case ModSource::Lfo: {
            sourcePicture(m, std::min(width, fs * 20));
            int shape = static_cast<int>(m.lfoShape);
            ImGui::SetNextItemWidth(fs * 8);
            if (ImGui::BeginCombo(tr("Shape"), tr(kLfoShapes[shape]))) {
                for (int s = 0; s < 6; ++s)
                    if (ImGui::Selectable(tr(kLfoShapes[s]), s == shape)) m.lfoShape = static_cast<LfoShape>(s), changed = true;
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(fs * 7);
            if (ImGui::BeginCombo(tr("Sync"), tr(lfoSyncNames()[m.sync]))) {
                for (int s = 0; s < lfoSyncCount(); ++s)
                    if (ImGui::Selectable(tr(lfoSyncNames()[s]), s == m.sync)) m.sync = s, changed = true;
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A division of the event's tempo instead of the rate (an event without a tempo uses the rate)."));
            ui::ValueSpec rate;
            rate.min = 0.01f, rate.max = 50.0f, rate.defaultValue = 1.0f, rate.scale = ui::ValueScale::Log, rate.unit = "Hz";
            changed |= ui::knob(tr("Rate"), &m.rate, rate);
            ImGui::SameLine();
            changed |= ui::knob(tr("Depth"), &m.depth, depthSpec(unit));
            ImGui::SameLine();
            ui::ValueSpec phase;
            phase.min = 0.0f, phase.max = 1.0f, phase.unit = "%";
            changed |= ui::knob(tr("Phase"), &m.phase, phase);
            changed |= ImGui::Checkbox(tr("Both ways"), &m.bipolar);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("On: up and down by the depth. Off: only towards the depth."));
            ImGui::SameLine();
            changed |= ImGui::Checkbox(tr("Random start"), &m.randomPhase);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Each play starts somewhere else in the cycle (many copies of a sound do not move together)."));
            break;
        }
        case ModSource::Envelope: {
            sourcePicture(m, std::min(width, fs * 20));
            changed |= ui::knob(tr("Attack"), &m.attack, secondsSpec(10.0f, 0.01f));
            ImGui::SameLine();
            changed |= ui::knob(tr("Hold"), &m.hold, secondsSpec(10.0f, 0.0f));
            ImGui::SameLine();
            changed |= ui::knob(tr("Decay"), &m.decay, secondsSpec(10.0f, 0.2f));
            ImGui::SameLine();
            ui::ValueSpec sustain;
            sustain.min = 0.0f, sustain.max = 1.0f, sustain.defaultValue = 1.0f, sustain.unit = "%";
            changed |= ui::knob(tr("Sustain"), &m.sustain, sustain);
            ImGui::SameLine();
            changed |= ui::knob(tr("Release"), &m.release, secondsSpec(10.0f, 0.3f));
            ImGui::SameLine();
            changed |= ui::knob(tr("Depth"), &m.depth, depthSpec(unit));
            break;
        }
        case ModSource::Random:
            changed |= ui::knob(tr("Depth"), &m.depth, depthSpec(unit));
            ImGui::SameLine();
            changed |= ImGui::Checkbox(tr("Both ways"), &m.bipolar);
            break;
        case ModSource::Follower: {
            std::string shown = m.follow;
            for (const AudioTrack& t : event.tracks)
                if (t.id == m.follow) shown = trf("Track: {}", t.name);
            if (m.follow.rfind("bus:", 0) == 0) shown = trf("Bus: {}", m.follow.substr(4));
            ImGui::SetNextItemWidth(fs * 12);
            if (ImGui::BeginCombo(tr("Follows"), shown.empty() ? tr("(choose)") : shown.c_str())) {
                for (const AudioTrack& t : event.tracks)
                    if (ImGui::Selectable(trf("Track: {}", t.name).c_str(), t.id == m.follow)) m.follow = t.id, changed = true;
                for (const std::string& b : ctx.buses)
                    if (ImGui::Selectable(trf("Bus: {}", b).c_str(), m.follow == "bus:" + b)) m.follow = "bus:" + b, changed = true;
                ImGui::EndCombo();
            }
            changed |= ui::knob(tr("Depth"), &m.depth, depthSpec(unit));
            ImGui::SameLine();
            changed |= ui::knob(tr("Attack"), &m.attack, secondsSpec(2.0f, 0.01f));
            ImGui::SameLine();
            changed |= ui::knob(tr("Release"), &m.release, secondsSpec(5.0f, 0.3f));
            ImGui::SameLine();
            ui::ValueSpec floor;
            floor.min = -90.0f, floor.max = -6.0f, floor.defaultValue = -60.0f, floor.unit = "dB", floor.decimals = 0;
            changed |= ui::knob(tr("Floor"), &m.floorDb, floor);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Below this level the follower reads 0; at 0 dB it reads 1 (the full depth)."));
            break;
        }
    }
    ImGui::PopID();
    return changed;
}

void drawModulation(ImDrawList* dl, const Modulation& m, ImVec2 at, ImVec2 size) { sourcePictureAt(dl, m, at, size); }

std::string modSourceLabel(const Modulation& m) {
    const std::string name = tr(kSourceShort[static_cast<int>(m.source)]);
    return m.source == ModSource::Parameter && !m.parameter.empty() ? name + ": " + m.parameter : name;
}

Modulation newModulation(const AudioEventDesc& event, const std::string& target, ModSource source, float timelineLength) {
    Modulation m;
    m.target = target;
    m.source = source;
    float lo = 0, hi = 0;
    unitRange(unitOfTarget(event, target), lo, hi);
    m.depth = hi * 0.25f;
    if (source == ModSource::Parameter || source == ModSource::Time) m.points = {{0.0f, 0.0f}, {source == ModSource::Time ? timelineLength : 1.0f, lo * 0.5f}};
    if (source == ModSource::Parameter && !event.parameters.empty()) m.parameter = event.parameters.front().name, m.points.front().x = event.parameters.front().min, m.points.back().x = event.parameters.front().max;
    return m;
}

bool modulationPanel(AudioEventDesc& event, int& selected, const ModulationContext& ctx) {
    const float fs = ImGui::GetFontSize();
    bool changed = false;
    if (selected >= static_cast<int>(event.modulations.size())) selected = static_cast<int>(event.modulations.size()) - 1;
    // ---- the list
    if (ImGui::BeginChild("modList", ImVec2(fs * 19, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) {
        int remove = -1;
        for (int i = 0; i < static_cast<int>(event.modulations.size()); ++i) {
            Modulation& m = event.modulations[static_cast<size_t>(i)];
            ImGui::PushID(i);
            if (ImGui::Checkbox("##on", &m.enabled)) changed = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("On / off"));
            ImGui::SameLine();
            const bool orphan = resolveModTarget(event, m.target).kind == ModTargetKind::None;
            const std::string label = modTargetLabel(event, m.target) + "  <-  " + tr(kSourceShort[static_cast<int>(m.source)]);
            if (orphan) ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Bad));
            if (ImGui::Selectable(label.c_str(), selected == i)) selected = i;
            if (orphan) ImGui::PopStyleColor();
            if (orphan && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("What it moved is gone (its track or effect was removed). It does nothing; it stays in the file until you remove it."));
            if (ImGui::BeginPopupContextItem("modMenu")) {
                if (ImGui::MenuItem(tr("Duplicate"))) {
                    Modulation copy = m;
                    copy.id.clear();
                    event.modulations.insert(event.modulations.begin() + i + 1, copy);
                    event.assignIds();
                    changed = true;
                }
                if (ImGui::MenuItem(tr("Remove"))) remove = i;
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        if (remove >= 0) {
            event.modulations.erase(event.modulations.begin() + remove);
            if (selected >= remove) --selected;
            changed = true;
        }
        if (event.modulations.empty())
            ui::helpBox(tr("Nothing moves yet. A modulation moves a volume, a pitch or any knob of an effect: by a parameter, along the timeline, with an LFO, an envelope, a random value or the level of another track."));
        if (ui::button(tr("+ Modulation"), ui::Icon::None, nullptr, false, ImGui::GetContentRegionAvail().x)) ImGui::OpenPopup("addMod");
        if (ImGui::BeginPopup("addMod")) {
            ImGui::TextDisabled("%s", tr("What it moves"));
            const std::string target = modTargetMenu(event);
            if (!target.empty()) {
                Modulation m;
                m.target = target;
                m.source = ModSource::Lfo;
                float lo = 0, hi = 0;
                unitRange(unitOfTarget(event, target), lo, hi);
                m.depth = hi * 0.25f;
                event.modulations.push_back(m);
                event.assignIds();
                selected = static_cast<int>(event.modulations.size()) - 1;
                changed = true;
            }
            ImGui::EndPopup();
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    // ---- the editor of the selected one
    if (ImGui::BeginChild("modEdit", ImVec2(0, 0), ImGuiChildFlags_None)) {
        if (selected < 0) {
            ui::emptyState(tr("No modulation selected"), tr("Pick one on the left, or add one with + Modulation."), ui::Icon::Info);
        } else {
            changed |= modulationEditor(event, selected, ctx);
        }
    }
    ImGui::EndChild();
    return changed;
}

}  // namespace me::editor::audioui

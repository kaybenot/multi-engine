#include "EffectsUi.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

#include "me/audio/EffectMath.h"
#include "me/editor/Colors.h"
#include "me/editor/Controls.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor::audioui {

using namespace me::audio;

namespace {

const PluginInfo* infoOf(const EffectElement& e) {
    const PluginFactory* f = findPlugin(e.plugin);
    return f ? f->info : nullptr;
}

ui::ValueSpec specOfParam(const ParamInfo& p) {
    ui::ValueSpec s;
    s.min = p.min;
    s.max = p.max;
    s.defaultValue = p.defaultValue;
    s.scale = p.scale == ParamScale::Log ? ui::ValueScale::Log : p.scale == ParamScale::Decibel ? ui::ValueScale::Decibel : ui::ValueScale::Linear;
    s.unit = p.unit ? p.unit : "";
    s.integer = p.type == ParamType::Integer;
    return s;
}

const char* categoryOrder[] = {"Filter", "Dynamics", "Space", "Modulation", "Distortion", "Pitch", "Utility", "Meter", "Spatial"};

std::map<std::string, EffectPanel>& panels() {
    static std::map<std::string, EffectPanel> p;
    return p;
}

// x of a frequency on a log axis 20 Hz .. 20 kHz, and back
float xOfHz(float hz, float x0, float w) { return x0 + std::log(std::clamp(hz, 20.0f, 20000.0f) / 20.0f) / std::log(1000.0f) * w; }
float hzOfX(float x, float x0, float w) { return 20.0f * std::pow(1000.0f, std::clamp((x - x0) / w, 0.0f, 1.0f)); }

// The grid of a frequency response: octaves, 0 dB.
void responseGrid(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float rangeDb) {
    dl->AddRectFilled(p0, p1, ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Frame));
    for (float hz : {100.0f, 1000.0f, 10000.0f}) {
        const float x = xOfHz(hz, p0.x, p1.x - p0.x);
        dl->AddLine(ImVec2(x, p0.y), ImVec2(x, p1.y), ui::color(ui::Role::GridMajor));
    }
    const float mid = (p0.y + p1.y) * 0.5f;
    dl->AddLine(ImVec2(p0.x, mid), ImVec2(p1.x, mid), ui::color(ui::Role::GridMajor));
    (void)rangeDb;
}

int g_eqBand = 3;  // the band the EQ panel edits (shared: one EQ is edited at a time)

// The EQ: its curve (the sum of the bands) over the live spectrum, a handle per band (drag: frequency and gain;
// click: that band below), the selected band's controls.
bool eqPanel(EffectElement& e, const PluginInfo& info, const ChainContext& ctx, bool& full) {
    full = false;
    bool changed = false;
    const float fs = ImGui::GetFontSize();
    const float w = std::max(fs * 16.0f, ImGui::GetContentRegionAvail().x), h = fs * 7.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + w, p0.y + h);
    ImGui::InvisibleButton("curve", ImVec2(w, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float range = 24.0f;
    responseGrid(dl, p0, p1, range);
    auto yOfDb = [&](float d) { return (p0.y + p1.y) * 0.5f - std::clamp(d, -range, range) / range * (h * 0.5f - 2.0f); };
    // the live spectrum of the preview / bus (when it plays)
    if (ctx.readout) {
        for (int b = 0; b < 64; ++b) {
            const float d = ctx.readout(e.id, b);
            if (d < -100.0f) continue;
            const float x0 = xOfHz(20.0f * std::pow(1000.0f, b / 64.0f), p0.x, w), x1 = xOfHz(20.0f * std::pow(1000.0f, (b + 1) / 64.0f), p0.x, w);
            const float y = p1.y - std::clamp((d + 90.0f) / 90.0f, 0.0f, 1.0f) * h;
            dl->AddRectFilled(ImVec2(x0, y), ImVec2(std::max(x0 + 1.0f, x1 - 1.0f), p1.y), ui::color(ui::Role::Waveform, 0.25f));
        }
    }
    auto band = [&](int b, const char* key) {
        const std::string id = "band" + std::to_string(b + 1) + "." + key;
        const int i = paramIndex(info, id);
        return e.param(id, i >= 0 ? info.params[i].defaultValue : 0.0f);
    };
    // the curve
    ImVec2 prev;
    for (int x = 0; x <= static_cast<int>(w); x += 2) {
        const float hz = hzOfX(p0.x + static_cast<float>(x), p0.x, w);
        float m = 1.0f;
        for (int b = 0; b < 8; ++b)
            if (band(b, "on") > 0.5f) m *= eqBandMagnitude(static_cast<int>(band(b, "type") + 0.5f), ctx.sampleRate, band(b, "frequency"), band(b, "gain"), band(b, "q"), hz);
        const ImVec2 pt(p0.x + static_cast<float>(x), yOfDb(20.0f * std::log10(std::max(m, 1e-6f))));
        if (x > 0) dl->AddLine(prev, pt, ui::color(ui::Role::Accent), 2.0f);
        prev = pt;
    }
    // handles
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    static int dragging = -1;
    for (int b = 0; b < 8; ++b) {
        const bool on = band(b, "on") > 0.5f;
        const int type = static_cast<int>(band(b, "type") + 0.5f);
        const bool hasGain = type <= 2;
        const ImVec2 hp(xOfHz(band(b, "frequency"), p0.x, w), hasGain ? yOfDb(band(b, "gain")) : (p0.y + p1.y) * 0.5f);
        dl->AddCircleFilled(hp, b == g_eqBand ? 6.0f : 4.5f, on ? ui::seriesColor(b) : ui::color(ui::Role::TextDim, 0.6f));
        char label[4];
        std::snprintf(label, sizeof(label), "%d", b + 1);
        dl->AddText(ImVec2(hp.x + 6.0f, hp.y - fs), ui::color(ui::Role::TextDim), label);
        if (ImGui::IsItemActivated() && std::fabs(mouse.x - hp.x) < 8.0f && std::fabs(mouse.y - hp.y) < 8.0f) {
            dragging = b;
            g_eqBand = b;
        }
    }
    if (ImGui::IsItemActive() && dragging >= 0 && !ctx.valuesOnly) {
        const std::string pre = "band" + std::to_string(dragging + 1) + ".";
        e.setParam(pre + "on", 1.0f);
        e.setParam(pre + "frequency", hzOfX(mouse.x, p0.x, w));
        const int type = static_cast<int>(band(dragging, "type") + 0.5f);
        if (type <= 2) e.setParam(pre + "gain", std::clamp(-(mouse.y - (p0.y + p1.y) * 0.5f) / (h * 0.5f - 2.0f) * range, -range, range));
        changed = true;
    }
    if (ImGui::IsItemDeactivated()) dragging = -1;
    if (ImGui::IsItemHovered() && dragging < 0) ImGui::SetTooltip("%s", tr("Drag a numbered handle: the band's frequency and gain. The band picked is edited below."));
    // the band picked: its controls
    for (int b = 0; b < 8; ++b) {
        if (b) ImGui::SameLine(0, 2);
        char label[8];
        std::snprintf(label, sizeof(label), "%d##b", b + 1);
        if (ui::button(label, ui::Icon::None, nullptr, b == g_eqBand)) g_eqBand = b;
    }
    const std::string group = "Band " + std::to_string(g_eqBand + 1);
    EffectElement copy = e;
    PluginInfo only = info;
    std::vector<ParamInfo> params;
    for (int i = 0; i < info.paramCount; ++i)
        if (info.params[i].group && group == info.params[i].group) params.push_back(info.params[i]);
    for (ParamInfo& p : params) p.group = nullptr;
    only.params = params.data();
    only.paramCount = static_cast<int>(params.size());
    only.flags = 0;
    if (effectControls(copy, only, ctx, false)) {
        e = copy;
        changed = true;
    }
    return changed;
}

// The compressor: its transfer curve (in -> out, dB) with the knee, and the gain reduction now.
bool compressorPanel(EffectElement& e, const PluginInfo& info, const ChainContext& ctx, bool& full) {
    full = true;
    const float fs = ImGui::GetFontSize();
    const float size = fs * 6.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + size, p0.y + size);
    ImGui::Dummy(ImVec2(size, size));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Frame));
    auto get = [&](const char* id) {
        const int i = paramIndex(info, id);
        return e.param(id, i >= 0 ? info.params[i].defaultValue : 0.0f);
    };
    const float threshold = get("threshold"), ratio = get("ratio"), knee = paramIndex(info, "knee") >= 0 ? get("knee") : 0.0f;
    auto pt = [&](float inDb, float outDb) { return ImVec2(p0.x + (inDb + 60.0f) / 60.0f * size, p1.y - (std::clamp(outDb, -60.0f, 0.0f) + 60.0f) / 60.0f * size); };
    dl->AddLine(pt(-60.0f, -60.0f), pt(0.0f, 0.0f), ui::color(ui::Role::GridMajor));
    ImVec2 prev = pt(-60.0f, compressorCurve(-60.0f, threshold, ratio, knee));
    for (float d = -59.0f; d <= 0.0f; d += 1.0f) {
        const ImVec2 q = pt(d, compressorCurve(d, threshold, ratio, knee));
        dl->AddLine(prev, q, ui::color(ui::Role::Accent), 2.0f);
        prev = q;
    }
    ImGui::SameLine();
    const float gr = ctx.readout ? ctx.readout(e.id, 0) : 0.0f;
    const float barH = size;
    const ImVec2 b0 = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(fs * 0.8f, barH));
    dl->AddRectFilled(b0, ImVec2(b0.x + fs * 0.8f, b0.y + barH), ui::color(ui::Role::MeterBack));
    dl->AddRectFilled(b0, ImVec2(b0.x + fs * 0.8f, b0.y + std::clamp(-gr / 24.0f, 0.0f, 1.0f) * barH), ui::color(ui::Role::Warn));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("Gain reduction {:.1f} dB", gr).c_str());
    return false;
}

// The filter: its response.
bool filterPanel(EffectElement& e, const PluginInfo& info, const ChainContext& ctx, bool& full) {
    full = true;
    const float fs = ImGui::GetFontSize();
    const float w = std::max(fs * 10.0f, ImGui::GetContentRegionAvail().x), h = fs * 4.5f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + w, p0.y + h);
    ImGui::Dummy(ImVec2(w, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    responseGrid(dl, p0, p1, 24.0f);
    auto get = [&](const char* id) {
        const int i = paramIndex(info, id);
        return e.param(id, i >= 0 ? info.params[i].defaultValue : 0.0f);
    };
    const int mode = static_cast<int>(get("mode") + 0.5f), slope = static_cast<int>(get("slope") + 0.5f);
    const float cutoff = get("cutoff"), res = get("resonance");
    ImVec2 prev;
    for (int x = 0; x <= static_cast<int>(w); x += 2) {
        const float hz = hzOfX(p0.x + static_cast<float>(x), p0.x, w);
        const float d = 20.0f * std::log10(std::max(filterMagnitude(mode, slope, cutoff, res, ctx.sampleRate, hz), 1e-6f));
        const ImVec2 pt(p0.x + static_cast<float>(x), (p0.y + p1.y) * 0.5f - std::clamp(d, -24.0f, 24.0f) / 24.0f * (h * 0.5f - 2.0f));
        if (x > 0) dl->AddLine(prev, pt, ui::color(ui::Role::Accent), 2.0f);
        prev = pt;
    }
    return false;
}

// The spectrum analyzer: bars of its 64 bands, live.
bool analyzerPanel(EffectElement& e, const PluginInfo&, const ChainContext& ctx, bool& full) {
    full = true;
    const float fs = ImGui::GetFontSize();
    const float w = std::max(fs * 10.0f, ImGui::GetContentRegionAvail().x), h = fs * 6.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + w, p0.y + h);
    ImGui::Dummy(ImVec2(w, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    responseGrid(dl, p0, p1, 0.0f);
    if (!ctx.readout) {
        dl->AddText(ImVec2(p0.x + 4, p0.y + 4), ui::color(ui::Role::TextDim), tr("Play the event to see its spectrum."));
        return false;
    }
    for (int b = 0; b < 64; ++b) {
        const float d = ctx.readout(e.id, b);
        const float x0 = p0.x + w * static_cast<float>(b) / 64.0f, x1 = p0.x + w * static_cast<float>(b + 1) / 64.0f;
        const float y = p1.y - std::clamp((d + 90.0f) / 90.0f, 0.0f, 1.0f) * h;
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(std::max(x0 + 1.0f, x1 - 1.0f), p1.y), ui::color(ui::Role::MeterLow));
    }
    ImGui::TextDisabled("%s", trf("peak {:.1f} dB, RMS {:.1f} dB", ctx.readout(e.id, 64), ctx.readout(e.id, 65)).c_str());
    return false;
}

// The loudness meter: its numbers, large.
bool loudnessPanel(EffectElement& e, const PluginInfo&, const ChainContext& ctx, bool& full) {
    full = true;
    if (!ctx.readout) {
        ImGui::TextDisabled("%s", tr("Play the event to measure it."));
        return false;
    }
    const char* names[5] = {TR_NOOP("Momentary"), TR_NOOP("Short-term"), TR_NOOP("Integrated"), TR_NOOP("True peak"), TR_NOOP("Range")};
    const char* units[5] = {"LUFS", "LUFS", "LUFS", "dBTP", "LU"};
    if (ImGui::BeginTable("loudness", 2)) {
        for (int i = 0; i < 5; ++i) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(tr(names[i]));
            ImGui::TableNextColumn();
            const float v = ctx.readout(e.id, i);
            ImGui::Text("%s", v <= -69.9f && i < 3 ? "-inf" : trf("{:.1f} {}", v, units[i]).c_str());
        }
        ImGui::EndTable();
    }
    return false;
}

// A sound graph as an instrument: which graph, how many voices, and the way to its editor.
bool soundGraphPanel(EffectElement& e, const PluginInfo&, const ChainContext& ctx, bool& full) {
    full = true;
    bool changed = false;
    const std::string current = e.state.is_object() ? e.state.value("graph", std::string()) : std::string();
    std::string shown;
    for (const auto& [id, path] : ctx.sounds)
        if (id == current) shown = path;
    if (ImGui::BeginCombo("##graph", shown.empty() ? tr("(choose a sound graph)") : shown.c_str(), ImGuiComboFlags_HeightLarge)) {
        bool any = false;
        for (const auto& [id, path] : ctx.sounds) {
            if (!path.ends_with(".soundgraph")) continue;
            any = true;
            if (!ImGui::Selectable(path.c_str(), id == current)) continue;
            if (!e.state.is_object()) e.state = nlohmann::json::object();
            e.state["graph"] = id;
            e.state.erase("desc");
            changed = true;
        }
        if (!any) ImGui::TextDisabled("%s", tr("None yet: Create > Sound Graph in the Project window."));
        ImGui::EndCombo();
    }
    if (!shown.empty() && ctx.openSound) {
        ImGui::SameLine();
        if (ui::button(tr("Edit"), ui::Icon::Tool, tr("Opens the graph that makes the sound"))) ctx.openSound(current);
    }
    int voices = e.state.is_object() ? e.state.value("voices", 8) : 8;
    if (ImGui::InputInt(tr("Voices"), &voices)) {
        if (!e.state.is_object()) e.state = nlohmann::json::object();
        e.state["voices"] = std::max(1, voices);
        changed = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Notes that can sound at once; each costs as much as the graph."));
    return changed;
}

// The convolution reverb: which sound is its impulse response (the element's state).
bool convolutionPanel(EffectElement& e, const PluginInfo&, const ChainContext& ctx, bool& full) {
    full = true;
    if (ctx.valuesOnly) return false;
    const std::string ir = e.state.is_object() && e.state.contains("ir") && e.state["ir"].is_string() ? e.state["ir"].get<std::string>() : std::string();
    std::string shown = ir.empty() ? std::string(tr("(none: silent)")) : ir;
    for (const auto& [id, path] : ctx.sounds)
        if (id == ir) shown = path;
    bool changed = false;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    if (ImGui::BeginCombo(tr("Impulse response"), shown.c_str())) {
        for (const auto& [id, path] : ctx.sounds)
            if (ImGui::Selectable(path.c_str(), id == ir)) {
                e.state = nlohmann::json{{"ir", id}};
                changed = true;
            }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A recording of a space answering a click (a WAV in Audio/Sources). Its length sets the cost."));
    return changed;
}

void registerBuiltinPanels() {
    static bool done = false;
    if (done) return;
    done = true;
    panels()["me.eq"] = &eqPanel;
    panels()["me.compressor"] = &compressorPanel;
    panels()["me.filter"] = &filterPanel;
    panels()["me.analyzer"] = &analyzerPanel;
    panels()["me.loudness"] = &loudnessPanel;
    panels()["me.convolution"] = &convolutionPanel;
    panels()["me.soundgraph"] = &soundGraphPanel;
}

// An element's panel and controls, the same in the rack and the mixer's popup.
bool elementPanelImpl(EffectElement& e, const PluginInfo& info, const ChainContext& ctx, bool wide) {
    registerBuiltinPanels();
    bool changed = false, full = true;
    if (auto it = panels().find(info.id); it != panels().end() && it->second) changed |= it->second(e, info, ctx, full);
    if (full) changed |= effectControls(e, info, ctx, wide);
    return changed;
}

}  // namespace

ui::ValueSpec valueSpec(const ParamInfo& p) { return specOfParam(p); }
bool elementPanel(EffectElement& e, const PluginInfo& info, const ChainContext& ctx, bool wide) { return elementPanelImpl(e, info, ctx, wide); }

void registerEffectPanel(const char* pluginId, EffectPanel panel) {
    registerBuiltinPanels();
    if (pluginId) panels()[pluginId] = panel;
}

void applyPreset(EffectElement& e, const PluginInfo& info, const PluginPreset& preset) {
    e.params.clear();
    for (int i = 0; i < info.paramCount; ++i) e.params.emplace_back(info.params[i].id, info.params[i].defaultValue);
    for (int k = 0; k < preset.count; ++k) e.setParam(preset.values[k].id, preset.values[k].value);
}

std::string elementName(const EffectElement& e) {
    if (const PluginInfo* info = infoOf(e)) return tr(info->name);
    return trf("Missing: {}", e.plugin);
}

EffectElement newElement(const std::vector<EffectElement>& chain, const PluginInfo& info) {
    EffectElement e;
    e.plugin = info.id;
    for (int n = 1;; ++n) {
        const std::string id = "fx" + std::to_string(n);
        if (std::none_of(chain.begin(), chain.end(), [&](const EffectElement& o) { return o.id == id; })) {
            e.id = id;
            break;
        }
    }
    for (int i = 0; i < info.paramCount; ++i) e.params.emplace_back(info.params[i].id, info.params[i].defaultValue);
    return e;
}

std::string instrumentMenu() {
    std::string chosen;
    bool any = false;
    for (const PluginFactory& f : plugins()) {
        if (f.info->kind != PluginKind::Instrument || (f.info->flags & kPluginHidden)) continue;
        any = true;
        if (ImGui::MenuItem(tr(f.info->name))) chosen = f.info->id;
        if (f.info->description && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(f.info->description));
    }
    if (!any) ImGui::TextDisabled("%s", tr("No instruments: enable the package me.audio.music (Package Manager)."));
    return chosen;
}

bool instrumentDevice(EffectElement& e, const ChainContext& ctx) {
    bool changed = false;
    const PluginInfo* info = infoOf(e);
    ImGui::PushID("instrument");
    if (ui::button((info ? std::string(tr(info->name)) : elementName(e)).c_str(), ui::Icon::None, tr("The track's instrument: click to choose another")))
        ImGui::OpenPopup("change");
    if (ImGui::BeginPopup("change")) {
        const std::string chosen = instrumentMenu();
        if (!chosen.empty() && chosen != e.plugin)
            if (const PluginFactory* f = findPlugin(chosen)) {
                const std::string id = e.id.empty() ? "inst" : e.id;
                e = newElement({}, *f->info);
                e.id = id;
                changed = true;
            }
        ImGui::EndPopup();
    }
    if (info && info->presetCount > 0) {
        ImGui::SameLine();
        if (ui::button(tr("Presets"))) ImGui::OpenPopup("presets");
        if (ImGui::BeginPopup("presets")) {
            for (int p = 0; p < info->presetCount; ++p)
                if (ImGui::MenuItem(tr(info->presets[p].name))) applyPreset(e, *info, info->presets[p]), changed = true;
            ImGui::EndPopup();
        }
    }
    if (!info) {
        ui::helpBox(trf("The instrument {} is not here (a package that is off?). The track is silent; its settings stay in the file.", e.plugin).c_str(), 1);
    } else {
        ImGui::PushItemWidth(ImGui::GetFontSize() * 16);
        changed |= elementPanelImpl(e, *info, ctx, true);
        ImGui::PopItemWidth();
    }
    ImGui::PopID();
    return changed;
}

std::string pluginMenu(bool allowSpatial) {
    std::map<std::string, std::vector<PluginFactory>> byCategory;
    for (const PluginFactory& f : plugins()) {
        if (f.info->kind != PluginKind::Effect || (f.info->flags & kPluginHidden)) continue;
        if ((f.info->flags & kPluginSpatial) && !allowSpatial) continue;
        byCategory[f.info->category ? f.info->category : "Utility"].push_back(f);
    }
    std::string chosen;
    std::vector<std::string> order(std::begin(categoryOrder), std::end(categoryOrder));
    for (const auto& [category, list] : byCategory)
        if (std::find(order.begin(), order.end(), category) == order.end()) order.push_back(category);
    for (const std::string& category : order) {
        auto it = byCategory.find(category);
        if (it == byCategory.end()) continue;
        if (!ImGui::BeginMenu(tr(category.c_str()))) continue;
        for (const PluginFactory& f : it->second) {
            if (ImGui::MenuItem(tr(f.info->name))) chosen = f.info->id;
            if (f.info->description && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(f.info->description));
        }
        ImGui::EndMenu();
    }
    return chosen;
}

bool effectControls(EffectElement& e, const PluginInfo& info, const ChainContext& ctx, bool wide) {
    bool changed = false;
    const float fs = ImGui::GetFontSize();
    const char* group = nullptr;
    int inRow = 0;
    const int perRow = wide ? 6 : 3;
    for (int i = 0; i < info.paramCount; ++i) {
        const ParamInfo& p = info.params[i];
        if (p.group && (!group || std::strcmp(group, p.group) != 0)) {
            group = p.group;
            ImGui::TextDisabled("%s", tr(p.group));
            inRow = 0;
        }
        float value = e.param(p.id, p.defaultValue);
        ImGui::PushID(p.id);
        if (p.type == ParamType::Toggle) {
            if (inRow > 0) ImGui::NewLine();
            bool on = value > 0.5f;
            if (ImGui::Checkbox(tr(p.name), &on)) {
                e.setParam(p.id, on ? 1.0f : 0.0f);
                changed = true;
            }
            inRow = 0;
        } else if (p.type == ParamType::Choice && p.choices && p.choiceCount > 0) {
            if (inRow > 0) ImGui::NewLine();
            int index = std::clamp(static_cast<int>(value + 0.5f), 0, p.choiceCount - 1);
            ImGui::SetNextItemWidth(fs * 8);
            if (ImGui::BeginCombo(tr(p.name), tr(p.choices[index]))) {
                for (int k = 0; k < p.choiceCount; ++k)
                    if (ImGui::Selectable(tr(p.choices[k]), k == index)) {
                        e.setParam(p.id, static_cast<float>(k));
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            inRow = 0;
        } else {
            const float knobWidth = std::max(fs * 4.2f, ImGui::CalcTextSize(tr(p.name)).x);
            if (inRow > 0 && inRow < perRow && ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + knobWidth <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
                ImGui::SameLine();
            else inRow = 0;
            if (ui::knob(tr(p.name), &value, specOfParam(p))) {
                e.setParam(p.id, value);
                changed = true;
            }
            ++inRow;
        }
        ImGui::PopID();
    }
    // a sidechain: what keys it
    if ((info.flags & kPluginSidechain) && !ctx.sidechainValues.empty()) {
        ImGui::NewLine();
        ImGui::SetNextItemWidth(fs * 9);
        auto label = [&](const std::string& v) -> std::string {
            for (size_t k = 0; k < ctx.sidechainValues.size(); ++k)
                if (ctx.sidechainValues[k] == v) return k < ctx.sidechainLabels.size() ? ctx.sidechainLabels[k] : v;
            return v;
        };
        if (ImGui::BeginCombo(tr("Driven by"), e.sidechain.empty() ? tr("its own level") : label(e.sidechain).c_str())) {
            if (ImGui::Selectable(tr("its own level"), e.sidechain.empty())) e.sidechain.clear(), changed = true;
            for (size_t k = 0; k < ctx.sidechainValues.size(); ++k)
                if (ImGui::Selectable(label(ctx.sidechainValues[k]).c_str(), ctx.sidechainValues[k] == e.sidechain)) e.sidechain = ctx.sidechainValues[k], changed = true;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Ducking: it gets quieter while another bus or track is loud (music under dialogue: put a compressor on Music, driven by Dialogue)."));
    }
    if (ctx.readout && std::strcmp(info.id, "me.limiter") == 0) {
        const float gr = ctx.readout(e.id, 0);
        ImGui::TextDisabled("%s", trf("Gain reduction {:.1f} dB", gr).c_str());
    }
    return changed;
}

bool chainList(const char* id, std::vector<EffectElement>& chain, const ChainContext& ctx, float width) {
    bool changed = false;
    int remove = -1, moveUp = -1;
    ImGui::PushID(id);
    for (int i = 0; i < static_cast<int>(chain.size()); ++i) {
        EffectElement& e = chain[static_cast<size_t>(i)];
        const PluginInfo* info = infoOf(e);
        ImGui::PushID(e.id.c_str());
        if (e.bypass || !info) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
        const bool clicked = ui::button(elementName(e).c_str(), info ? ui::Icon::None : ui::Icon::Warning, nullptr, false, width);
        if (e.bypass || !info) ImGui::PopStyleVar();
        if (clicked && info) ImGui::OpenPopup("effect");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", info ? tr("Click: its settings. Right-click: move, bypass, remove.")
                                         : tr("Its plugin is not here (a package that is off?): it passes the sound through and keeps its settings."));
        if (!ctx.valuesOnly && ImGui::BeginPopupContextItem("effectMenu")) {
            if (ImGui::MenuItem(tr("Bypass"), nullptr, e.bypass)) e.bypass = !e.bypass, changed = true;
            if (ImGui::MenuItem(tr("Move up"), nullptr, false, i > 0)) moveUp = i;
            if (ImGui::MenuItem(tr("Move down"), nullptr, false, i + 1 < static_cast<int>(chain.size()))) moveUp = i + 1;
            if (info && info->presetCount > 0 && ImGui::BeginMenu(tr("Presets"))) {
                for (int p = 0; p < info->presetCount; ++p)
                    if (ImGui::MenuItem(tr(info->presets[p].name))) applyPreset(e, *info, info->presets[p]), changed = true;
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem(tr("Remove"))) remove = i;
            ImGui::EndPopup();
        }
        if (info && ImGui::BeginPopup("effect")) {
            ImGui::TextUnformatted(tr(info->name));
            if (!ctx.valuesOnly) {
                ImGui::SameLine();
                changed |= ImGui::Checkbox(tr("Bypass"), &e.bypass);
            }
            ImGui::PushItemWidth(ImGui::GetFontSize() * 16);
            changed |= elementPanelImpl(e, *info, ctx, false);
            ImGui::PopItemWidth();
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (moveUp > 0) {
        std::swap(chain[static_cast<size_t>(moveUp)], chain[static_cast<size_t>(moveUp - 1)]);
        changed = true;
    }
    if (remove >= 0) {
        chain.erase(chain.begin() + remove);
        changed = true;
    }
    if (!ctx.valuesOnly && ui::button(tr("+ Effect"), ui::Icon::None, nullptr, false, width)) ImGui::OpenPopup("addEffect");
    if (ImGui::BeginPopup("addEffect")) {
        const std::string chosen = pluginMenu(ctx.allowSpatial);
        if (!chosen.empty())
            if (const PluginFactory* f = findPlugin(chosen)) {
                chain.push_back(newElement(chain, *f->info));
                changed = true;
            }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

bool chainRack(const char* id, std::vector<EffectElement>& chain, const ChainContext& ctx) {
    bool changed = false;
    const float fs = ImGui::GetFontSize();
    int remove = -1, moveFrom = -1, moveTo = -1;
    ImGui::PushID(id);
    const float height = std::max(fs * 9.0f, ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize - 4.0f);
    if (ImGui::BeginChild("rack", ImVec2(0, height + ImGui::GetStyle().ScrollbarSize), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
        for (int i = 0; i < static_cast<int>(chain.size()); ++i) {
            EffectElement& e = chain[static_cast<size_t>(i)];
            const PluginInfo* info = infoOf(e);
            int knobs = 0;
            if (info)
                for (int p = 0; p < info->paramCount; ++p) knobs += info->params[p].type == ParamType::Float || info->params[p].type == ParamType::Integer;
            const bool custom = info && (std::strcmp(info->id, "me.eq") == 0);
            const float width = fs * (custom ? 22.0f : info && knobs >= 3 ? 17.5f : 12.0f);
            ImGui::PushID(e.id.c_str());
            if (i > 0) ImGui::SameLine();
            if (ImGui::BeginChild("device", ImVec2(width, height), ImGuiChildFlags_Borders)) {
                // the title: drag it to move the device
                if (ui::iconButton("bypass", e.bypass ? ui::Icon::EyeOff : ui::Icon::Eye, e.bypass ? tr("Bypassed: click to turn it on") : tr("On: click to bypass"), !e.bypass))
                    e.bypass = !e.bypass, changed = true;
                ImGui::SameLine();
                ImGui::Selectable(elementName(e).c_str(), false, ImGuiSelectableFlags_None, ImVec2(std::max(fs, ImGui::GetContentRegionAvail().x - fs * 1.8f), 0));
                if (ImGui::BeginDragDropSource()) {
                    ImGui::SetDragDropPayload("ME_AUDIO_EFFECT", &i, sizeof(int));
                    ImGui::TextUnformatted(elementName(e).c_str());
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_AUDIO_EFFECT"); p && p->DataSize == sizeof(int)) {
                        std::memcpy(&moveFrom, p->Data, sizeof(int));
                        moveTo = i;
                    }
                    ImGui::EndDragDropTarget();
                }
                if (ImGui::IsItemHovered() && !ImGui::IsMouseDragging(ImGuiMouseButton_Left) && info && info->description)
                    ImGui::SetTooltip("%s", tr(info->description));
                ImGui::SameLine();
                if (ui::iconButton("menu", ui::Icon::Dots, tr("Move, remove"))) ImGui::OpenPopup("deviceMenu");
                if (ImGui::BeginPopup("deviceMenu")) {
                    if (info && info->presetCount > 0 && ImGui::BeginMenu(tr("Presets"))) {
                        for (int p = 0; p < info->presetCount; ++p)
                            if (ImGui::MenuItem(tr(info->presets[p].name))) applyPreset(e, *info, info->presets[p]), changed = true;
                        ImGui::EndMenu();
                    }
                    if (ImGui::MenuItem(tr("Move left"), nullptr, false, i > 0)) moveFrom = i, moveTo = i - 1;
                    if (ImGui::MenuItem(tr("Move right"), nullptr, false, i + 1 < static_cast<int>(chain.size()))) moveFrom = i, moveTo = i + 1;
                    if (ImGui::MenuItem(tr("Bypass"), nullptr, e.bypass)) e.bypass = !e.bypass, changed = true;
                    if (ImGui::MenuItem(tr("Remove"))) remove = i;
                    ImGui::EndPopup();
                }
                ImGui::Separator();
                if (!info) {
                    ui::helpBox(trf("The plugin {} is not here (a package that is off?). The sound goes past it; its settings stay in the file.", e.plugin).c_str(), 1);
                } else {
                    if (e.bypass) ImGui::BeginDisabled();
                    changed |= elementPanelImpl(e, *info, ctx, false);
                    if (e.bypass) ImGui::EndDisabled();
                }
            }
            ImGui::EndChild();
            ImGui::PopID();
        }
        if (!chain.empty()) ImGui::SameLine();
        if (ui::button(tr("+ Effect"), ui::Icon::Plus, tr("Add an effect at the end of the chain"))) ImGui::OpenPopup("addEffect");
        if (ImGui::BeginPopup("addEffect")) {
            const std::string chosen = pluginMenu(ctx.allowSpatial);
            if (!chosen.empty())
                if (const PluginFactory* f = findPlugin(chosen)) {
                    chain.push_back(newElement(chain, *f->info));
                    changed = true;
                }
            ImGui::EndPopup();
        }
        if (chain.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", tr("No effects: + Effect adds one (EQ, compressor, reverb ...)."));
        }
    }
    ImGui::EndChild();
    if (moveFrom >= 0 && moveTo >= 0 && moveFrom != moveTo && moveFrom < static_cast<int>(chain.size()) && moveTo < static_cast<int>(chain.size())) {
        EffectElement moved = chain[static_cast<size_t>(moveFrom)];
        chain.erase(chain.begin() + moveFrom);
        chain.insert(chain.begin() + moveTo, std::move(moved));
        changed = true;
    }
    if (remove >= 0) {
        chain.erase(chain.begin() + remove);
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

}  // namespace me::editor::audioui

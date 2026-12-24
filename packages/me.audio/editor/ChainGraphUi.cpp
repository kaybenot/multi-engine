#include "ChainGraphUi.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/audio/ChainGraph.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/editor/Controls.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"

namespace me::editor::audioui {

using namespace me::audio;

namespace {

constexpr const char* kClipboardTag = "me.audio-effects";
constexpr const char* kSpatialPlugin = "me.panner";  // "3D here": the engine puts the project's spatializer in its place
constexpr float kPadding = 8.0f;

const PluginInfo* infoOf(const EffectElement& e) {
    const PluginFactory* f = findPlugin(e.plugin);
    return f ? f->info : nullptr;
}
bool spatial(const EffectElement& e) {
    const PluginInfo* info = infoOf(e);
    return info && (info->flags & kPluginSpatial);
}

// How far to the right the next node starts, in graph units.
float columnOf(const EffectElement& e) { return spatial(e) ? 345.0f : 250.0f; }

ui::Hue hueOf(const PluginInfo& info) {
    const std::string_view c = info.category ? info.category : "";
    if (info.kind == PluginKind::Instrument) return ui::Hue::Violet;
    if (c == "Spatial") return ui::Hue::Orange;
    if (c == "Dynamics") return ui::Hue::Red;
    if (c == "Filter") return ui::Hue::Teal;
    if (c == "Space") return ui::Hue::Blue;
    if (c == "Distortion") return ui::Hue::Amber;
    if (c == "Modulation" || c == "Pitch") return ui::Hue::Magenta;
    if (c == "Meter" || c == "Utility") return ui::Hue::Steel;
    return ui::Hue::Indigo;
}

ui::ValueSpec levelSpec() {
    ui::ValueSpec s;
    s.min = -60.0f, s.max = 24.0f, s.defaultValue = 0.0f, s.scale = ui::ValueScale::Decibel, s.unit = "dB", s.decimals = 1;
    return s;
}
ui::ValueSpec pitchSpec() {
    ui::ValueSpec s;
    s.min = -24.0f, s.max = 24.0f, s.defaultValue = 0.0f, s.unit = "st", s.decimals = 1;
    return s;
}

const char* const kModNames[] = {TR_NOOP("Curve of a parameter"), TR_NOOP("Curve in time"), TR_NOOP("LFO"), TR_NOOP("Envelope"), TR_NOOP("Random value"), TR_NOOP("Level follower")};
const char* const kModHelp[] = {TR_NOOP("Moves a knob by a value of the game: speed, distance, health."),
                                TR_NOOP("Moves a knob along the event's timeline."),
                                TR_NOOP("Moves a knob up and down by itself."),
                                TR_NOOP("Moves a knob when the event starts and when it ends."),
                                TR_NOOP("Sets a knob a little differently at every play."),
                                TR_NOOP("Moves a knob by how loud a track or a bus is.")};

}  // namespace

bool canvasParam(const ParamInfo& p, float& value, ImVec2 at, float width) {
    bool changed = false;
    ImGui::PushID(p.id);
    if (p.type == ParamType::Toggle) {
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y - ImGui::GetFrameHeight() * 0.5f));
        bool on = value > 0.5f;
        if (ImGui::Checkbox("##v", &on)) value = on ? 1.0f : 0.0f, changed = true;
    } else if (p.type == ParamType::Choice && p.choices && p.choiceCount > 0) {
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y - ImGui::GetFrameHeight() * 0.5f));
        ImGui::SetNextItemWidth(width);
        const int index = std::clamp(static_cast<int>(std::lround(value)), 0, p.choiceCount - 1);
        if (ImGui::BeginCombo("##v", tr(p.choices[index]))) {
            for (int k = 0; k < p.choiceCount; ++k)
                if (ImGui::Selectable(tr(p.choices[k]), k == index)) value = static_cast<float>(k), changed = true;
            ImGui::EndCombo();
        }
    } else {
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y - ImGui::GetFrameHeight() * 0.5f));
        changed = ui::valueSlider("##v", &value, valueSpec(p), width);
    }
    ImGui::PopID();
    return changed;
}

CanvasNodeId ChainGraphView::idOf(const std::string& name) { return static_cast<CanvasNodeId>(fnv1a64(name) | 1u); }

// Whether a modulation belongs on this graph: it moves something here, or nothing yet.
bool ChainGraphView::mine(const Modulation& m) const {
    if (m.target.empty()) return true;
    if (m.target == scope_->volumeTarget || m.target == scope_->pitchTarget) return true;
    for (const EffectElement& e : work_) {
        const std::string stem = scope_->prefix + e.id + ".";
        if (m.target.compare(0, stem.size(), stem) == 0) return true;
    }
    return false;
}

void ChainGraphView::collect() {
    items_.clear();
    order_.clear();
    for (size_t k = 0; k < work_.size(); ++k) {
        EffectElement& e = work_[k];
        Item item;
        item.element = static_cast<int>(k);
        if (e.plugin == kChainInPlugin) {
            if (scope_->volumeDb || !scope_->volumeTarget.empty()) item.ins.push_back({false, -1, scope_->volumeDb, scope_->volumeTarget});
            if (scope_->pitch || !scope_->pitchTarget.empty()) item.ins.push_back({false, -2, scope_->pitch, scope_->pitchTarget});
        } else {
            item.ins.push_back({true, -1, nullptr, {}});
            if (const PluginInfo* info = infoOf(e)) {
                // small effects show every knob, large ones their first few and whatever is wired
                const bool all = info->paramCount <= 9;
                int numbers = 0;
                for (int i = 0; i < info->paramCount; ++i) {
                    const ParamInfo& p = info->params[i];
                    const std::string address = addressOf(e, p.id);
                    const bool moved = std::any_of(scope_->event->modulations.begin(), scope_->event->modulations.end(), [&](const Modulation& m) { return m.target == address; });
                    if (p.type == ParamType::Toggle || p.type == ParamType::Choice || !p.modulatable) {
                        if (all) item.options.push_back(i);
                    } else if (all || numbers < 4 || moved) {
                        item.ins.push_back({false, i, nullptr, address});
                        ++numbers;
                    }
                }
            }
        }
        const CanvasNodeId id = elementNode(e.id);
        items_[id] = std::move(item);
        order_.push_back(id);
    }
    for (size_t k = 0; k < scope_->event->modulations.size(); ++k) {
        const Modulation& m = scope_->event->modulations[k];
        if (!mine(m)) continue;
        Item item;
        item.modulation = static_cast<int>(k);
        const CanvasNodeId id = idOf("m:" + m.id);
        items_[id] = std::move(item);
        order_.push_back(id);
    }
}

void ChainGraphView::canvasNodes(std::vector<CanvasNode>& nodes) {
    // a modulation without a place stands under what it moves
    std::map<std::string, int> below;
    for (CanvasNodeId id : order_) {
        const Item& item = items_[id];
        CanvasNode n;
        n.id = id;
        if (item.modulation >= 0) {
            Modulation& m = scope_->event->modulations[static_cast<size_t>(item.modulation)];
            if (m.x == 0.0f && m.y == 0.0f) {
                float x = 40.0f, y = 60.0f;
                std::string owner = "in";
                for (const EffectElement& e : work_)
                    if (e.plugin == kChainInPlugin ? m.target == scope_->volumeTarget || m.target == scope_->pitchTarget
                                                   : m.target.compare(0, scope_->prefix.size() + e.id.size() + 1, scope_->prefix + e.id + ".") == 0)
                        x = e.x, y = e.y, owner = e.id;
                m.x = x - 210.0f;
                m.y = y + 190.0f + 130.0f * static_cast<float>(below[owner]++);
            }
            n.x = m.x, n.y = m.y;
            n.title = modSourceLabel(m);
            n.header = ui::hueFill(ui::Hue::Lime);
            n.description = tr(kModHelp[static_cast<int>(m.source)]);
            n.minWidth = 170.0f;
            n.outs.push_back({"", ui::portColor(ui::Port::Curve), true, !m.target.empty()});
            if (m.source == ModSource::Lfo) n.options = {tr("Rate"), tr("Depth")};
            else if (m.source != ModSource::Parameter && m.source != ModSource::Time) n.options = {tr("Depth")};
            if (m.source == ModSource::Lfo || m.source == ModSource::Envelope) n.bodyHeight = 40.0f;
            if (!m.enabled) n.title += std::string("  (") + tr("off") + ")";
            nodes.push_back(std::move(n));
            continue;
        }
        const EffectElement& e = work_[static_cast<size_t>(item.element)];
        n.x = e.x, n.y = e.y;
        n.minWidth = 210.0f;
        const bool in = e.plugin == kChainInPlugin, out = e.plugin == kChainOutPlugin;
        const PluginInfo* info = infoOf(e);
        n.title = in ? scope_->source : out ? scope_->output : spatial(e) ? std::string(tr("Spatialize")) : elementName(e);
        n.header = in || out ? ui::hueFill(ui::Hue::Green) : info ? ui::hueFill(hueOf(*info), e.bypass ? 0.45f : 1.0f) : ui::hueFill(ui::Hue::Gray);
        if (e.bypass) n.title += std::string("  (") + tr("off") + ")";
        if (in) n.minWidth = 190.0f;
        if (out) n.minWidth = 150.0f;
        if (!in && !out) {
            if (info) n.description = spatial(e) ? tr("Places the sound in the world: how it gets quieter with the distance, where it is heard from. Select it for its settings.") : info->description ? tr(info->description) : "";
            else n.error = trf("The plugin {} is not here (a package that is off?). The sound goes past it; its settings stay in the file.", e.plugin);
        }
        for (int o : item.options) n.options.push_back(tr(info->params[o].name));
        for (size_t i = 0; i < item.ins.size(); ++i) {
            const Port& p = item.ins[i];
            CanvasPort port;
            if (p.sound) {
                port.name = tr("Sound");
                port.color = ui::portColor(ui::Port::Vector4);
                port.connected = !e.inputs.empty();
            } else {
                port.name = p.param >= 0 ? tr(info->params[p.param].name) : p.param == -1 ? tr("Volume") : tr("Pitch");
                port.color = ui::portColor(ui::Port::Curve);
                port.connected = std::any_of(scope_->event->modulations.begin(), scope_->event->modulations.end(), [&](const Modulation& m) { return !p.address.empty() && m.target == p.address; });
                port.inlineWidth = 96.0f;
            }
            n.ins.push_back(std::move(port));
        }
        if (!out) n.outs.push_back({"", ui::portColor(ui::Port::Vector4), true, true});
        nodes.push_back(std::move(n));
    }
}

void ChainGraphView::canvasLinks(std::vector<CanvasLink>& links) {
    for (const EffectElement& e : work_)
        for (const EffectLink& l : e.inputs) links.push_back({{elementNode(l.from), 0, true}, {elementNode(e.id), 0, false}, ui::portColor(ui::Port::Vector4)});
    for (const auto& [id, item] : items_)
        for (size_t i = 0; i < item.ins.size(); ++i) {
            if (item.ins[i].address.empty()) continue;
            for (const Modulation& m : scope_->event->modulations)
                if (m.target == item.ins[i].address) links.push_back({{idOf("m:" + m.id), 0, true}, {id, static_cast<int>(i), false}, ui::portColor(ui::Port::Curve)});
        }
}

void ChainGraphView::drawNodeWidgets(const CanvasNode& node, const CanvasNodeLayout& l, float zoom) {
    const auto it = items_.find(node.id);
    if (it == items_.end() || zoom < 0.45f) return;
    const Item& item = it->second;
    const float right = l.max.x - kPadding * zoom;
    if (item.modulation >= 0) {
        Modulation& m = scope_->event->modulations[static_cast<size_t>(item.modulation)];
        const ModTarget target = resolveModTarget(*scope_->event, m.target);
        for (size_t o = 0; o < node.options.size(); ++o) {
            ui::ValueSpec s;
            float* value = &m.depth;
            if (m.source == ModSource::Lfo && o == 0) {
                value = &m.rate;
                s.min = 0.01f, s.max = 50.0f, s.defaultValue = 1.0f, s.scale = ui::ValueScale::Log, s.unit = "Hz";
            } else {
                const float reach = target.unit == ModUnit::Decibels ? 24.0f : target.unit == ModUnit::Semitones ? 24.0f : target.unit == ModUnit::Octaves ? 6.0f : 1.0f;
                s.min = -reach, s.max = reach, s.unit = target.unit == ModUnit::Range ? "%" : modUnitName(target.unit);
            }
            ImGui::SetCursorScreenPos(ImVec2(l.optionWidgets[o].x, l.optionWidgets[o].y - ImGui::GetFrameHeight() * 0.5f));
            ImGui::PushID(static_cast<int>(o));
            changed_ |= ui::valueSlider("##v", value, s, right - l.optionWidgets[o].x);
            ImGui::PopID();
        }
        if (node.bodyHeight > 0.0f) drawModulation(ImGui::GetWindowDrawList(), m, l.bodyMin, ImVec2(l.bodyMax.x - l.bodyMin.x, l.bodyMax.y - l.bodyMin.y));
        return;
    }
    EffectElement& e = work_[static_cast<size_t>(item.element)];
    const PluginInfo* info = infoOf(e);
    for (size_t o = 0; info && o < item.options.size(); ++o) {
        const ParamInfo& p = info->params[item.options[o]];
        float value = e.param(p.id, p.defaultValue);
        if (canvasParam(p, value, l.optionWidgets[o], right - l.optionWidgets[o].x)) e.setParam(p.id, value), changed_ = true;
    }
    for (size_t i = 0; i < item.ins.size(); ++i) {
        const Port& port = item.ins[i];
        const float width = right - l.inValues[i].x;
        if (port.sound || width < 12.0f) continue;
        if (port.param >= 0) {
            const ParamInfo& p = info->params[port.param];
            float value = e.param(p.id, p.defaultValue);
            if (canvasParam(p, value, l.inValues[i], width)) e.setParam(p.id, value), changed_ = true;
        } else if (port.value) {
            ImGui::SetCursorScreenPos(ImVec2(l.inValues[i].x, l.inValues[i].y - ImGui::GetFrameHeight() * 0.5f));
            ImGui::PushID(port.param);
            changed_ |= ui::valueSlider("##v", port.value, port.param == -1 ? levelSpec() : pitchSpec(), width);
            ImGui::PopID();
        }
    }
}

void ChainGraphView::moveNodes(const std::set<CanvasNodeId>& nodes, float dx, float dy) {
    for (CanvasNodeId id : nodes) {
        const auto it = items_.find(id);
        if (it == items_.end()) continue;
        if (it->second.modulation >= 0) {
            Modulation& m = scope_->event->modulations[static_cast<size_t>(it->second.modulation)];
            m.x += dx, m.y += dy;
        } else {
            EffectElement& e = work_[static_cast<size_t>(it->second.element)];
            e.x += dx, e.y += dy;
        }
    }
    changed_ = true;
}

bool ChainGraphView::connect(CanvasPin output, CanvasPin input) {
    const auto from = items_.find(output.node), to = items_.find(input.node);
    if (from == items_.end() || to == items_.end() || input.port >= static_cast<int>(to->second.ins.size())) return false;
    const Port& port = to->second.ins[static_cast<size_t>(input.port)];
    if (from->second.modulation >= 0) {
        if (port.sound || port.address.empty()) {
            logInfo("{}", tr("An LFO, an envelope or a curve moves a knob: wire it to a knob's pin, not to the sound."));
            return false;
        }
        Modulation& m = scope_->event->modulations[static_cast<size_t>(from->second.modulation)];
        if (m.target == port.address) return false;
        const ModUnit before = resolveModTarget(*scope_->event, m.target).unit;
        const bool moves = !m.target.empty();
        Modulation wired = m;
        wired.target = port.address;
        // another kind of knob: its depth starts at something that can be heard there
        if (const ModTarget t = resolveModTarget(*scope_->event, port.address); !moves || t.unit != before)
            wired.depth = newModulation(*scope_->event, port.address, m.source, 1.0f).depth;
        if (moves) {  // one source for two knobs: a copy, whose depth is its own
            wired.id.clear();
            wired.y += 130.0f;
            scope_->event->modulations.push_back(wired);
        } else {
            m = wired;
        }
        changed_ = true;
        return true;
    }
    if (!port.sound) {
        logInfo("{}", tr("A knob is moved by an LFO, an envelope or a curve. To move it by how loud a sound is, add a Level follower."));
        return false;
    }
    const std::string a = work_[static_cast<size_t>(from->second.element)].id, b = work_[static_cast<size_t>(to->second.element)].id;
    if (!linkChain(work_, a, b)) {
        if (chainReaches(work_, b, a)) logInfo("{}", tr("That would send the sound around in a circle. For echoes use a Delay."));
        return false;
    }
    changed_ = true;
    return true;
}

CanvasPin ChainGraphView::detachInput(CanvasPin input) {
    const auto it = items_.find(input.node);
    if (it == items_.end() || input.port >= static_cast<int>(it->second.ins.size())) return {};
    const Port& port = it->second.ins[static_cast<size_t>(input.port)];
    if (port.sound) {
        EffectElement& e = work_[static_cast<size_t>(it->second.element)];
        if (e.inputs.empty()) return {};
        const std::string from = e.inputs.back().from;
        e.inputs.pop_back();
        changed_ = true;
        return {elementNode(from), 0, true};
    }
    for (Modulation& m : scope_->event->modulations)
        if (!port.address.empty() && m.target == port.address) {
            m.target.clear();
            changed_ = true;
            return {idOf("m:" + m.id), 0, true};
        }
    return {};
}

void ChainGraphView::deleteLink(const CanvasLink& link) {
    const auto from = items_.find(link.from.node), to = items_.find(link.to.node);
    if (from == items_.end() || to == items_.end()) return;
    if (from->second.modulation >= 0) scope_->event->modulations[static_cast<size_t>(from->second.modulation)].target.clear();
    else unlinkChain(work_, work_[static_cast<size_t>(from->second.element)].id, work_[static_cast<size_t>(to->second.element)].id);
    changed_ = true;
}

void ChainGraphView::disconnectNodes(const std::set<CanvasNodeId>& nodes) {
    std::set<std::string> gone;
    for (CanvasNodeId id : nodes)
        if (const auto it = items_.find(id); it != items_.end()) {
            if (it->second.modulation >= 0) scope_->event->modulations[static_cast<size_t>(it->second.modulation)].target.clear();
            else gone.insert(work_[static_cast<size_t>(it->second.element)].id);
        }
    for (EffectElement& e : work_) {
        if (gone.count(e.id)) e.inputs.clear();
        std::erase_if(e.inputs, [&](const EffectLink& l) { return gone.count(l.from) != 0; });
    }
    changed_ = true;
}

void ChainGraphView::deleteNodes(const std::set<CanvasNodeId>& nodes) {
    std::set<std::string> elements, modulations;
    for (CanvasNodeId id : nodes)
        if (const auto it = items_.find(id); it != items_.end()) {
            if (it->second.modulation >= 0) modulations.insert(scope_->event->modulations[static_cast<size_t>(it->second.modulation)].id);
            else if (const EffectElement& e = work_[static_cast<size_t>(it->second.element)]; !isChainEnd(e)) elements.insert(e.id);
        }
    for (const std::string& id : elements) {
        for (const EffectElement& e : work_)
            if (e.id == id && spatial(e) && scope_->whole) scope_->event->spatial = false;
        const std::string stem = scope_->prefix + id + ".";
        std::erase_if(scope_->event->modulations, [&](const Modulation& m) { return m.target.compare(0, stem.size(), stem) == 0; });
        removeFromChain(work_, id);
    }
    std::erase_if(scope_->event->modulations, [&](const Modulation& m) { return modulations.count(m.id) != 0; });
    canvas_.selection().clear();
    changed_ = true;
    collect();
}

void ChainGraphView::copyNodes(const std::set<CanvasNodeId>& nodes) {
    nlohmann::json list = nlohmann::json::array();
    for (CanvasNodeId id : order_)
        if (const auto it = items_.find(id); it != items_.end() && nodes.count(id) && it->second.element >= 0)
            if (const EffectElement& e = work_[static_cast<size_t>(it->second.element)]; !isChainEnd(e)) list.push_back(e.toJson());
    if (!list.empty()) copyGraphClipboard(kClipboardTag, list);
}

std::set<CanvasNodeId> ChainGraphView::paste(float x, float y) {
    nlohmann::json list;
    std::set<CanvasNodeId> added;
    if (!readGraphClipboard(kClipboardTag, list) || !list.is_array()) return added;
    std::map<std::string, std::string> names;
    std::vector<size_t> pasted;
    float x0 = 1e9f, y0 = 1e9f;
    for (const auto& j : list) {
        EffectElement e = EffectElement::fromJson(j);
        if (spatial(e)) continue;
        const std::string old = e.id;
        const int at = addToChain(work_, e.plugin);
        e.id = work_[static_cast<size_t>(at)].id;
        e.wired = true;
        x0 = std::min(x0, e.x), y0 = std::min(y0, e.y);
        names[old] = e.id;
        work_[static_cast<size_t>(at)] = std::move(e);
        pasted.push_back(static_cast<size_t>(at));
    }
    for (size_t at : pasted) {
        EffectElement& e = work_[at];
        std::erase_if(e.inputs, [&](const EffectLink& l) { return !names.count(l.from); });
        for (EffectLink& l : e.inputs) l.from = names[l.from];
        e.x += x - x0, e.y += y - y0;
        added.insert(elementNode(e.id));
    }
    changed_ = changed_ || !added.empty();
    collect();
    return added;
}

void ChainGraphView::nodeMenu(const std::set<CanvasNodeId>& selection) {
    if (selection.size() != 1) return;
    const auto it = items_.find(*selection.begin());
    if (it == items_.end()) return;
    if (it->second.modulation >= 0) {
        Modulation& m = scope_->event->modulations[static_cast<size_t>(it->second.modulation)];
        if (ImGui::MenuItem(tr("On"), nullptr, m.enabled)) m.enabled = !m.enabled, changed_ = true;
        return;
    }
    EffectElement& e = work_[static_cast<size_t>(it->second.element)];
    if (isChainEnd(e)) return;
    if (ImGui::MenuItem(tr("Bypass"), nullptr, e.bypass)) e.bypass = !e.bypass, changed_ = true;
    const PluginInfo* info = infoOf(e);
    if (info && info->presetCount > 0 && ImGui::BeginMenu(tr("Presets"))) {
        for (int p = 0; p < info->presetCount; ++p)
            if (ImGui::MenuItem(tr(info->presets[p].name))) applyPreset(e, *info, info->presets[p]), changed_ = true;
        ImGui::EndMenu();
    }
}

// A new effect, wired so that it is heard at once: to the pin a link was dragged from, else after the selected node, else
// before the output. Its index in work_.
int ChainGraphView::addEffect(const std::string& plugin, float x, float y, CanvasPin pin, bool place) {
    const PluginFactory* f = findPlugin(plugin);
    if (!f) return -1;
    const bool space = (f->info->flags & kPluginSpatial) != 0;
    if (space) {
        for (const EffectElement& e : work_)
            if (spatial(e)) {
                logInfo("{}", tr("The event is placed in space already: move that node."));
                return -1;
            }
        scope_->event->spatial = true;
    }
    std::string before, after;  // it goes between these two
    if (pin.valid()) {
        const auto it = items_.find(pin.node);
        if (it != items_.end() && it->second.element >= 0) (pin.output ? before : after) = work_[static_cast<size_t>(it->second.element)].id;
    } else if (canvas_.selection().size() == 1) {
        const auto it = items_.find(*canvas_.selection().begin());
        if (it != items_.end() && it->second.element >= 0 && work_[static_cast<size_t>(it->second.element)].plugin != kChainOutPlugin) before = work_[static_cast<size_t>(it->second.element)].id;
    }
    const int at = addToChain(work_, plugin);
    EffectElement& e = work_[static_cast<size_t>(at)];
    const std::string id = e.id;
    for (int i = 0; i < f->info->paramCount; ++i) e.params.emplace_back(f->info->params[i].id, f->info->params[i].defaultValue);
    std::vector<EffectLink> takes;  // the links it goes into
    if (pin.valid()) {
        if (!before.empty()) linkChain(work_, before, id);
        if (!after.empty()) linkChain(work_, id, after);
    } else {
        if (before.empty()) {  // at the end (before the spatializer, which ends a 3D event)
            after = kChainOutId;
            for (const EffectElement& o : work_) {
                if (o.plugin == kChainOutPlugin) after = o.id;
            }
            for (const EffectElement& o : work_)
                if (o.id != id && spatial(o)) after = o.id;
            for (EffectElement& o : work_)
                if (o.id == after) takes = o.inputs, o.inputs = {EffectLink{id}};
            for (EffectElement& o : work_)
                if (o.id == id) o.inputs = takes;
        } else {  // what took the selected node's sound takes the new one's
            for (EffectElement& o : work_)
                for (EffectLink& l : o.inputs)
                    if (o.id != id && l.from == before) l.from = id;
            linkChain(work_, before, id);
        }
    }
    EffectElement& made = work_[static_cast<size_t>(at)];
    if (place) {
        made.x = x, made.y = y;
    } else {  // where it fits in the row: the nodes right of it make room
        float px = 40.0f, py = 60.0f;
        for (const EffectElement& o : work_)
            for (const EffectLink& l : made.inputs)
                if (o.id == l.from) px = std::max(px, o.x + columnOf(o)), py = o.y;
        for (EffectElement& o : work_)
            if (o.id != id && o.x >= px - 40.0f) o.x += columnOf(made);
        made.x = px, made.y = py;
    }
    changed_ = true;
    collect();
    canvas_.selection() = {elementNode(id)};
    return at;
}

void ChainGraphView::addModulation(ModSource source, float x, float y, CanvasPin pin) {
    std::string target;
    if (pin.valid() && !pin.output)
        if (const auto it = items_.find(pin.node); it != items_.end() && pin.port < static_cast<int>(it->second.ins.size())) target = it->second.ins[static_cast<size_t>(pin.port)].address;
    Modulation m = newModulation(*scope_->event, target, source, scope_->modulation.timelineLength);
    if (target.empty()) m.depth = 0.25f;
    m.x = x == 0.0f ? 1.0f : x, m.y = y;
    scope_->event->modulations.push_back(m);
    scope_->event->assignIds();
    canvas_.selection() = {idOf("m:" + scope_->event->modulations.back().id)};
    changed_ = true;
    collect();
}

void ChainGraphView::drawSearch() {
    struct Choice {
        std::string plugin;
        int source = -1;
    };
    std::vector<NodeSearchEntry> entries;
    std::vector<Choice> choices;
    bool sound = true, knob = true;
    if (const CanvasPin pin = search_.pin(); pin.valid()) {
        const auto it = items_.find(pin.node);
        if (it != items_.end()) {
            const bool isSound = it->second.element >= 0 && (pin.output || (pin.port < static_cast<int>(it->second.ins.size()) && it->second.ins[static_cast<size_t>(pin.port)].sound));
            sound = isSound;
            knob = !isSound && !pin.output;
        }
    }
    if (sound)
        for (const PluginFactory& f : plugins()) {
            if (f.info->kind != PluginKind::Effect || (f.info->flags & kPluginHidden)) continue;
            const bool space = (f.info->flags & kPluginSpatial) != 0;
            if (space && (!scope_->whole || std::strcmp(f.info->id, kSpatialPlugin) != 0)) continue;
            entries.push_back({space ? tr("Spatialize") : tr(f.info->name), tr(f.info->category ? f.info->category : "Utility"),
                               space ? tr("Places the sound in the world: how it gets quieter with the distance, where it is heard from. Select it for its settings.")
                                     : f.info->description ? tr(f.info->description) : "",
                               {f.info->name}, f.info->id});
            choices.push_back({f.info->id, -1});
        }
    if (knob)
        for (int s = 0; s < 6; ++s) {
            entries.push_back({tr(kModNames[s]), tr("What moves a knob"), tr(kModHelp[s]), {kModNames[s], "modulation"}, "mod" + std::to_string(s)});
            choices.push_back({{}, s});
        }
    const int picked = search_.draw("##effectsearch", entries, search_.pin().valid());
    if (picked < 0) return;
    const Choice& c = choices[static_cast<size_t>(picked)];
    if (c.source >= 0) addModulation(static_cast<ModSource>(c.source), search_.x(), search_.y(), search_.pin());
    else addEffect(c.plugin, search_.x(), search_.y(), search_.pin(), true);
}

void ChainGraphView::drawPanel() {
    const float fs = ImGui::GetFontSize();
    const auto it = canvas_.selection().size() == 1 ? items_.find(*canvas_.selection().begin()) : items_.end();
    if (it == items_.end()) {
        ui::hint(tr("The sound runs from left to right. Right-click or Space: add an effect, or an LFO that moves a knob. Drag from a pin to a pin to wire, Alt+click a wire to cut it, Delete removes a node. Click a node for all its settings."));
        return;
    }
    const Item item = it->second;
    if (item.modulation >= 0) {
        Modulation& m = scope_->event->modulations[static_cast<size_t>(item.modulation)];
        ImGui::TextUnformatted(modSourceLabel(m).c_str());
        ImGui::SameLine();
        changed_ |= ImGui::Checkbox(tr("On"), &m.enabled);
        ImGui::Separator();
        changed_ |= modulationEditor(*scope_->event, item.modulation, scope_->modulation);
        return;
    }
    EffectElement& e = work_[static_cast<size_t>(item.element)];
    ImGui::PushID(e.id.c_str());
    if (e.plugin == kChainInPlugin) {
        ImGui::TextUnformatted(scope_->source.c_str());
        ImGui::Separator();
        if (scope_->sourcePanel) changed_ |= scope_->sourcePanel();
    } else {
        const PluginInfo* info = infoOf(e);
        const bool out = e.plugin == kChainOutPlugin, space = spatial(e);
        if (!out && !space) {
            if (ui::iconButton("bypass", e.bypass ? ui::Icon::EyeOff : ui::Icon::Eye, e.bypass ? tr("Bypassed: click to turn it on") : tr("On: click to bypass"), !e.bypass)) e.bypass = !e.bypass, changed_ = true;
            ImGui::SameLine();
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted((out ? scope_->output : space ? std::string(tr("Spatialize")) : elementName(e)).c_str());
        if (!out && info && info->presetCount > 0) {
            ImGui::SameLine();
            if (ui::button(tr("Presets"))) ImGui::OpenPopup("presets");
            if (ImGui::BeginPopup("presets")) {
                for (int p = 0; p < info->presetCount; ++p)
                    if (ImGui::MenuItem(tr(info->presets[p].name))) applyPreset(e, *info, info->presets[p]), changed_ = true;
                ImGui::EndPopup();
            }
        }
        ImGui::Separator();
        // what is mixed into it, when it is more than one sound
        if (e.inputs.size() > 1) {
            ImGui::TextDisabled("%s", tr("Mixed into it"));
            for (EffectLink& l : e.inputs) {
                std::string from = l.from;
                for (const EffectElement& o : work_)
                    if (o.id == l.from) from = o.plugin == kChainInPlugin ? scope_->source : elementName(o);
                ImGui::PushID(l.from.c_str());
                ui::ValueSpec s = levelSpec();
                changed_ |= ui::valueSlider(from.c_str(), &l.gainDb, s, fs * 9);
                ImGui::PopID();
            }
            ImGui::Separator();
        }
        if (out || space) {
            if (scope_->outputPanel) changed_ |= scope_->outputPanel();
        } else if (!info) {
            ui::helpBox(trf("The plugin {} is not here (a package that is off?). The sound goes past it; its settings stay in the file.", e.plugin).c_str(), 1);
        } else {
            ImGui::PushItemWidth(fs * 9);
            changed_ |= elementPanel(e, *info, scope_->effects, false);
            ImGui::PopItemWidth();
        }
    }
    ImGui::PopID();
}

void ChainGraphView::store() {
    bool has = false;
    for (const EffectElement& e : work_) has = has || spatial(e);
    // the settings may have turned 3D off or on
    std::vector<EffectElement>& chain = *scope_->chain;
    if (scope_->whole && has && !scope_->event->spatial)
        for (size_t k = work_.size(); k-- > 0;)
            if (spatial(work_[k])) removeFromChain(work_, work_[k].id);
    if (chainPlain(work_)) {
        chain.clear();
        return;
    }
    // a 3D event whose only node is its spatializer, as every 3D event has one: nothing to write
    if (work_.size() == 3 && scope_->whole) {
        const EffectElement* space = nullptr;
        for (const EffectElement& e : work_)
            if (spatial(e)) space = &e;
        bool plain = space && space->plugin == kSpatialPlugin && !space->bypass && space->inputs.size() == 1 && space->inputs[0].gainDb == 0.0f;
        for (const EffectElement& e : work_)
            if (e.plugin == kChainOutPlugin) plain = plain && e.inputs.size() == 1 && e.inputs[0].from == space->id && e.inputs[0].gainDb == 0.0f;
        if (plain)
            for (const auto& [id, value] : space->params)
                if (const PluginInfo* info = infoOf(*space))
                    if (const int i = paramIndex(*info, id); i >= 0 && info->params[i].defaultValue != value) plain = false;
        if (plain) {
            chain.clear();
            return;
        }
    }
    chain = work_;
}

bool ChainGraphView::draw(GraphScope& scope, bool focused) {
    scope_ = &scope;
    changed_ = false;
    work_ = *scope.chain;
    wireChain(work_);
    if (scope.whole && scope.event->spatial && std::none_of(work_.begin(), work_.end(), [](const EffectElement& e) { return spatial(e); })) {
        // the spatializer every 3D event ends with, shown where it is
        const std::string id = work_[static_cast<size_t>(addToChain(work_, kSpatialPlugin))].id;
        EffectElement* space = nullptr;
        for (EffectElement& e : work_)
            if (e.id == id) space = &e;
        for (EffectElement& e : work_)
            if (e.plugin == kChainOutPlugin) {
                space->inputs = std::move(e.inputs);
                e.inputs = {EffectLink{id}};
                space->x = e.x, space->y = e.y;
                e.x += columnOf(*space);
            }
    }
    collect();
    const float fs = ImGui::GetFontSize();
    // the toolbar
    if (ui::button(tr("Add effect"), ui::Icon::Plus, tr("After the selected node, or at the end"))) ImGui::OpenPopup("addEffect");
    if (ImGui::BeginPopup("addEffect")) {
        const std::string chosen = pluginMenu(scope.whole && !scope.event->spatial);
        if (!chosen.empty()) addEffect(chosen, 0, 0, {}, false);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ui::button(tr("Add movement"), ui::Icon::Plus, tr("An LFO, an envelope, a curve of a game parameter ...: wire it to the knob it should move"))) ImGui::OpenPopup("addMod");
    if (ImGui::BeginPopup("addMod")) {
        for (int s = 0; s < 6; ++s) {
            if (ImGui::MenuItem(tr(kModNames[s]))) {
                const ImVec2 c = canvas_.center(view_);
                addModulation(static_cast<ModSource>(s), c.x - 80.0f, c.y + 60.0f, {});
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr(kModHelp[s]));
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ui::button(tr("Arrange"), ui::Icon::Grid, tr("Places the nodes in columns from left to right"))) {
        layoutChain(work_, 250.0f);
        for (const EffectElement& e : work_)  // the spatializer is wider than a column
            if (spatial(e))
                for (EffectElement& o : work_)
                    if (o.x > e.x + 1.0f) o.x += columnOf(e) - 250.0f;
        for (const auto& [id, item] : items_)
            if (item.modulation >= 0) scope.event->modulations[static_cast<size_t>(item.modulation)].x = scope.event->modulations[static_cast<size_t>(item.modulation)].y = 0.0f;
        changed_ = true;
        framed_ = false;
    }
    // the canvas, and the panel of what is selected
    const float panelW = std::clamp(ImGui::GetContentRegionAvail().x * 0.34f, fs * 16.0f, fs * 27.0f);
    if (ImGui::BeginChild("canvas", ImVec2(std::max(fs * 14.0f, ImGui::GetContentRegionAvail().x - panelW - ImGui::GetStyle().ItemSpacing.x), 0), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        canvas_.draw(*this, view_, focused);
        if (!framed_ && canvas_.canvasMax().x > canvas_.canvasMin().x + 60.0f && canvas_.layout(order_.front())) canvas_.frame(view_, false), view_.zoom = std::min(view_.zoom, 1.0f), framed_ = true;
        drawSearch();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("panel", ImVec2(0, 0), ImGuiChildFlags_Borders)) drawPanel();
    ImGui::EndChild();
    if (changed_) store();
    scope_ = nullptr;
    return changed_;
}

}  // namespace me::editor::audioui

#include "SoundGraphEditor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "AudioUi.h"
#include "ChainGraphUi.h"
#include "EffectsUi.h"
#include "NotesUi.h"
#include "Waveforms.h"
#include "me/audio/OfflineRender.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/Controls.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/runtime/Project.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::audio;

namespace {

constexpr const char* kClipboardTag = "me.audio-soundnodes";
constexpr float kPadding = 8.0f;
constexpr uint32_t kPeakFrames = 64;

ui::Hue hueOf(std::string_view category) {
    if (category == "Sources") return ui::Hue::Violet;
    if (category == "Envelopes and modulation") return ui::Hue::Lime;
    if (category == "Math") return ui::Hue::Steel;
    if (category == "Filters") return ui::Hue::Teal;
    if (category == "Shaping") return ui::Hue::Amber;
    if (category == "Space") return ui::Hue::Blue;
    return ui::Hue::Green;
}
bool control(const SoundNodeInfo& info) { return std::string_view(info.category) == "Envelopes and modulation"; }

bool multiline(const char* label, std::string& value, ImVec2 size) {
    std::vector<char> buffer(value.begin(), value.end());
    buffer.resize(value.size() + 1024, 0);
    if (!ImGui::InputTextMultiline(label, buffer.data(), buffer.size(), size)) return false;
    value = buffer.data();
    return true;
}

}  // namespace

CanvasNodeId SoundGraphEditor::idOf(const std::string& name) { return static_cast<CanvasNodeId>(fnv1a64(name) | 1u); }

SoundGraphEditor::SoundGraphEditor() {
    doc_.bind({
        .snapshot = [this] { return graph_.toJson(); },
        .restore = [this](const nlohmann::json& j) {
            graph_ = SoundGraphDesc::fromJson(j);
            render();
        },
        .save = [this](std::string* error) {
            if (!loaded_ || !writeSoundGraph(path_, graph_, error)) return false;
            AudioEngine::instance().reloadProject();
            return true;
        },
    });
}

SoundGraphEditor::~SoundGraphEditor() { stopPreview(); }

void SoundGraphEditor::stopPreview() {
    if (preview_) AudioEngine::instance().stop(preview_, true);
    preview_ = 0;
    keys_.stop();
}

void SoundGraphEditor::open(EditorContext& context, const fs::path& file) {
    context_ = &context;
    if (file == path_ && loaded_) return;
    doc_.guard([this, file] { load(file); });
}

void SoundGraphEditor::load(const fs::path& file) {
    stopPreview();
    path_ = file;
    error_.clear();
    loaded_ = readSoundGraph(file, graph_, &error_);
    graph_.layout();
    canvas_.selection().clear();
    framed_ = false;
    shown_ = {};
    doc_.opened();
    if (loaded_) render();
}

void SoundGraphEditor::filesChanged() {
    if (!loaded_ || doc_.dirty()) return;
    SoundGraphDesc disk;
    if (!readSoundGraph(path_, disk)) return;
    disk.layout();
    if (disk.toJson() == graph_.toJson()) return;
    graph_ = std::move(disk);
    doc_.opened();
    render();
}

void SoundGraphEditor::changed(bool sound) {
    doc_.changed();
    if (sound) render();
}

// The sound is made again in the background: an older graph that has not started is dropped.
void SoundGraphEditor::render() {
    if (!context_) return;
    shareSoundPaths(context_->assets());
    const uint64_t generation = ++generation_;
    const uint32_t stats = AudioEngine::instance().stats().sampleRate;
    const uint32_t rate = stats ? stats : 48000;
    const fs::path folder = context_->project().libraryDir() / "AudioPreview";
    work_.clear();
    work_.run([this, generation, rate, folder, graph = graph_] {
        Render r;
        r.generation = generation;
        r.sound = renderSoundGraph(graph, rate, sharedSoundLoader(), &r.issues);
        if (r.sound) {
            r.analysis = analyzeSound(*r.sound);
            r.peaks = soundPeaks(*r.sound, kPeakFrames);
            // two files in turns: the one that plays is not written over
            std::error_code ec;
            fs::create_directories(folder, ec);
            r.file = folder / (generation % 2 ? "sound-a.wav" : "sound-b.wav");
            writeWavFile(r.file, r.sound->samples.data(), r.sound->frames, r.sound->channels, r.sound->sampleRate, 32);
        }
        std::lock_guard lock(mutex_);
        finished_.push_back(std::move(r));
    });
}

void SoundGraphEditor::takeRender() {
    bool fresh = false;
    {
        std::lock_guard lock(mutex_);
        for (Render& r : finished_)
            if (r.generation > shown_.generation) shown_ = std::move(r), fresh = true;
        finished_.clear();
    }
    if (!fresh || shown_.generation != generation_) return;
    const bool sounding = preview_ && AudioEngine::instance().playing(preview_);
    if (playWhenReady_ || (auto_ && !ImGui::IsAnyMouseDown()) || (sounding && graph_.loop)) play();
}

void SoundGraphEditor::play() {
    AudioEngine& engine = AudioEngine::instance();
    if (preview_) engine.stop(preview_, true);
    preview_ = 0;
    playWhenReady_ = shown_.generation != generation_;
    if (playWhenReady_ || !shown_.sound) return;
    auto d = std::make_shared<AudioEventDesc>();
    d->spatial = false;
    AudioTrack& t = d->tracks.emplace_back();
    t.id = "t1";
    AudioClip& c = t.clips.emplace_back();
    c.id = "c1";
    c.loop = graph_.loop;
    const AssetId sound = fnv1a64("sound graph preview") + shown_.generation;  // (another name for the cache every time)
    c.sounds.push_back({sound, 1.0f});
    d->files.emplace_back(sound, shown_.file);
    PlayParams p;
    p.owner = this;
    preview_ = engine.play(0, d, p);
}

// ------------------------------------------------------------------------------------ the canvas

void SoundGraphEditor::collect() {
    items_.clear();
    for (size_t k = 0; k < graph_.nodes.size(); ++k) {
        const SoundNode& n = graph_.nodes[k];
        Item item;
        item.node = static_cast<int>(k);
        item.params = n.paramInfos();
        if (const SoundNodeInfo* info = findSoundNode(n.type)) {
            item.text = (info->flags & (kNodeFormula | kNodeSound | kNodeEffect | kNodeMacro)) != 0;
            for (int i = 0; i < info->inputCount; ++i) item.ins.push_back({info->inputs[i].id, -1});
        }
        const bool all = item.params.size() <= 10;
        int numbers = 0;
        for (size_t i = 0; i < item.params.size(); ++i) {
            const ParamInfo& p = item.params[i];
            if (!p.modulatable) {
                if (all) item.options.push_back(static_cast<int>(i));
            } else if (all || numbers < 5 || n.links(p.id)) {
                item.ins.push_back({p.id, static_cast<int>(i)});
                ++numbers;
            }
        }
        items_[idOf(n.id)] = std::move(item);
    }
}

void SoundGraphEditor::canvasNodes(std::vector<CanvasNode>& nodes) {
    for (const SoundNode& s : graph_.nodes) {
        const Item& item = items_[idOf(s.id)];
        const SoundNodeInfo* info = findSoundNode(s.type);
        CanvasNode n;
        n.id = idOf(s.id);
        n.x = s.x, n.y = s.y;
        n.title = info ? tr(info->name) : trf("Missing: {}", s.type);
        n.header = info ? ui::hueFill(hueOf(info->category)) : ui::hueFill(ui::Hue::Gray);
        n.description = info ? tr(info->description) : "";
        n.minWidth = 190.0f;
        for (const SoundGraphIssue& i : shown_.issues)
            if (i.node == s.id) n.error += (n.error.empty() ? "" : "\n") + i.text;
        if (item.text) {
            n.options.push_back(info->flags & kNodeFormula ? "=" : info->flags & kNodeSound ? tr("Sound") : info->flags & kNodeEffect ? tr("Effect") : tr("Macro"));
            if (info->flags & kNodeFormula) n.minWidth = 300.0f;
        }
        for (int o : item.options) n.options.push_back(tr(item.params[static_cast<size_t>(o)].name));
        for (const Port& p : item.ins) {
            CanvasPort port;
            port.name = p.param >= 0 ? tr(item.params[static_cast<size_t>(p.param)].name) : p.input;
            if (p.param < 0 && info)
                for (int i = 0; i < info->inputCount; ++i)
                    if (p.input == info->inputs[i].id) port.name = tr(info->inputs[i].name);
            port.color = ui::portColor(p.param >= 0 ? ui::Port::Curve : ui::Port::Vector4);
            port.connected = s.links(p.input) != nullptr;
            port.inlineWidth = p.param >= 0 ? 92.0f : 0.0f;
            n.ins.push_back(std::move(port));
        }
        if (s.type != "output") n.outs.push_back({"", ui::portColor(info && control(*info) ? ui::Port::Curve : ui::Port::Vector4), true, true});
        if (s.type == "curve") n.bodyHeight = 46.0f;
        nodes.push_back(std::move(n));
    }
}

void SoundGraphEditor::canvasLinks(std::vector<CanvasLink>& links) {
    for (const SoundNode& s : graph_.nodes) {
        const Item& item = items_[idOf(s.id)];
        for (size_t i = 0; i < item.ins.size(); ++i)
            if (const std::vector<SoundLink>* from = s.links(item.ins[i].input))
                for (const SoundLink& l : *from) {
                    const SoundNode* source = graph_.find(l.from);
                    const SoundNodeInfo* info = source ? findSoundNode(source->type) : nullptr;
                    if (source) links.push_back({{idOf(l.from), 0, true}, {idOf(s.id), static_cast<int>(i), false}, ui::portColor(info && control(*info) ? ui::Port::Curve : ui::Port::Vector4)});
                }
    }
}

// The formula, the sound, the effect or the macro of a node.
bool SoundGraphEditor::textWidget(SoundNode& node, const SoundNodeInfo& info, float width, bool large) {
    bool c = false;
    ImGui::SetNextItemWidth(width);
    if (info.flags & kNodeFormula) {
        if (large) c = multiline("##text", node.text, ImVec2(width, ImGui::GetFontSize() * 5.0f));
        else c = audioui::inputText("##text", node.text);
    } else if (info.flags & kNodeSound) {
        const AssetInfo* sound = node.sound ? context_->assets().find(node.sound) : nullptr;
        if (ImGui::BeginCombo("##text", sound ? pathToUtf8(sound->path.stem()).c_str() : tr("(choose a sound)"), ImGuiComboFlags_HeightLarge)) {
            for (const AssetInfo* a : context_->assets().list(AssetType::Audio)) {
                if (a->path == path_) continue;
                if (ImGui::Selectable((pathToUtf8(a->path.stem()) + "##" + a->relative).c_str(), a->id == node.sound)) node.sound = a->id, c = true;
            }
            ImGui::EndCombo();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
                AssetId id = 0;
                std::memcpy(&id, p->Data, sizeof(id));
                if (const AssetInfo* a = context_->assets().find(id); a && a->type == AssetType::Audio) node.sound = id, c = true;
            }
            ImGui::EndDragDropTarget();
        }
    } else if (info.flags & kNodeEffect) {
        const PluginFactory* f = findPlugin(node.text);
        if (ImGui::BeginCombo("##text", f ? tr(f->info->name) : node.text.c_str(), ImGuiComboFlags_HeightLarge)) {
            const std::string chosen = audioui::pluginMenu(false);
            if (!chosen.empty() && chosen != node.text) {
                node.text = chosen;
                node.params.clear();
                std::erase_if(node.inputs, [](const auto& i) { return i.first != "in"; });
                c = true;
            }
            ImGui::EndCombo();
        }
    } else if (info.flags & kNodeMacro) {
        if (ImGui::BeginCombo("##text", node.text.empty() ? tr("(choose)") : node.text.c_str())) {
            for (const SoundMacro& m : graph_.macros)
                if (ImGui::Selectable(m.name.c_str(), m.name == node.text)) node.text = m.name, c = true;
            ImGui::Separator();
            if (ImGui::Selectable(tr("New macro"))) {
                SoundMacro m;
                for (int k = 1; m.name.empty() || std::any_of(graph_.macros.begin(), graph_.macros.end(), [&](const SoundMacro& o) { return o.name == m.name; }); ++k)
                    m.name = "Macro " + std::to_string(k);
                node.text = m.name;
                graph_.macros.push_back(m);
                c = true;
            }
            ImGui::EndCombo();
        }
    }
    return c;
}

void SoundGraphEditor::drawNodeWidgets(const CanvasNode& cn, const CanvasNodeLayout& l, float zoom) {
    const auto it = items_.find(cn.id);
    if (it == items_.end() || zoom < 0.45f) return;
    const Item& item = it->second;
    SoundNode& node = graph_.nodes[static_cast<size_t>(item.node)];
    const SoundNodeInfo* info = findSoundNode(node.type);
    if (!info) return;
    const float right = l.max.x - kPadding * zoom;
    size_t row = 0;
    if (item.text) {
        ImGui::SetCursorScreenPos(ImVec2(l.optionWidgets[0].x, l.optionWidgets[0].y - ImGui::GetFrameHeight() * 0.5f));
        edited_ |= textWidget(node, *info, right - l.optionWidgets[0].x, false);
        ++row;
    }
    auto param = [&](const ParamInfo& p, ImVec2 at) {
        float value = node.param(p.id, p.defaultValue);
        if (audioui::canvasParam(p, value, at, right - at.x)) node.setParam(p.id, value), edited_ = true;
    };
    for (int o : item.options) param(item.params[static_cast<size_t>(o)], l.optionWidgets[row++]);
    for (size_t i = 0; i < item.ins.size(); ++i)
        if (item.ins[i].param >= 0 && !cn.ins[i].connected) param(item.params[static_cast<size_t>(item.ins[i].param)], l.inValues[i]);
    if (cn.bodyHeight > 0.0f && !node.points.empty()) {  // the curve's shape
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(l.bodyMin, l.bodyMax, ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Frame));
        float lo = 0.0f, hi = 1e-6f;
        for (const auto& [t, v] : node.points) lo = std::min(lo, v), hi = std::max(hi, v);
        const float seconds = std::max(1e-3f, node.points.back().first);
        auto at = [&](float t, float v) { return ImVec2(l.bodyMin.x + t / seconds * (l.bodyMax.x - l.bodyMin.x), l.bodyMax.y - 2.0f - (v - lo) / (hi - lo) * (l.bodyMax.y - l.bodyMin.y - 4.0f)); };
        const bool steps = node.param("shape", 0.0f) == 2.0f;
        for (size_t i = 0; i + 1 < node.points.size(); ++i) {
            const ImVec2 a = at(node.points[i].first, node.points[i].second), b = at(node.points[i + 1].first, node.points[i + 1].second);
            if (steps) dl->AddLine(a, ImVec2(b.x, a.y), ui::color(ui::Role::Accent), 1.5f), dl->AddLine(ImVec2(b.x, a.y), b, ui::color(ui::Role::Accent), 1.5f);
            else dl->AddLine(a, b, ui::color(ui::Role::Accent), 1.5f);
        }
    }
}

void SoundGraphEditor::moveNodes(const std::set<CanvasNodeId>& nodes, float dx, float dy) {
    for (CanvasNodeId id : nodes)
        if (const auto it = items_.find(id); it != items_.end()) {
            SoundNode& n = graph_.nodes[static_cast<size_t>(it->second.node)];
            n.x += dx, n.y += dy;
        }
    changed(false);
}

bool SoundGraphEditor::connect(CanvasPin output, CanvasPin input) {
    const auto from = items_.find(output.node), to = items_.find(input.node);
    if (from == items_.end() || to == items_.end() || input.port >= static_cast<int>(to->second.ins.size())) return false;
    const std::string a = graph_.nodes[static_cast<size_t>(from->second.node)].id, b = graph_.nodes[static_cast<size_t>(to->second.node)].id;
    if (!graph_.link(a, b, to->second.ins[static_cast<size_t>(input.port)].input)) {
        if (graph_.reaches(b, a)) logInfo("{}", tr("That would close a circle: only a Delay node may send a sound back."));
        return false;
    }
    changed();
    return true;
}

CanvasPin SoundGraphEditor::detachInput(CanvasPin input) {
    const auto it = items_.find(input.node);
    if (it == items_.end() || input.port >= static_cast<int>(it->second.ins.size())) return {};
    SoundNode& n = graph_.nodes[static_cast<size_t>(it->second.node)];
    const std::string& name = it->second.ins[static_cast<size_t>(input.port)].input;
    if (!n.links(name)) return {};
    std::vector<SoundLink>& links = n.wire(name);
    const std::string from = links.back().from;
    links.pop_back();
    changed();
    return {idOf(from), 0, true};
}

void SoundGraphEditor::deleteLink(const CanvasLink& link) {
    const auto from = items_.find(link.from.node), to = items_.find(link.to.node);
    if (from == items_.end() || to == items_.end()) return;
    const std::string id = graph_.nodes[static_cast<size_t>(from->second.node)].id;
    std::erase_if(graph_.nodes[static_cast<size_t>(to->second.node)].wire(to->second.ins[static_cast<size_t>(link.to.port)].input), [&](const SoundLink& l) { return l.from == id; });
    changed();
}

void SoundGraphEditor::disconnectNodes(const std::set<CanvasNodeId>& nodes) {
    for (SoundNode& n : graph_.nodes) {
        if (nodes.count(idOf(n.id))) n.inputs.clear();
        for (auto& [input, links] : n.inputs) std::erase_if(links, [&](const SoundLink& l) { return nodes.count(idOf(l.from)) != 0; });
    }
    changed();
}

void SoundGraphEditor::deleteNodes(const std::set<CanvasNodeId>& nodes) {
    std::vector<std::string> gone;
    for (const SoundNode& n : graph_.nodes)
        if (nodes.count(idOf(n.id)) && n.type != "output") gone.push_back(n.id);
    for (const std::string& id : gone) graph_.remove(id);
    canvas_.selection().clear();
    changed();
    collect();
}

void SoundGraphEditor::copyNodes(const std::set<CanvasNodeId>& nodes) {
    SoundGraphDesc part;
    for (const SoundNode& n : graph_.nodes)
        if (nodes.count(idOf(n.id)) && n.type != "output") part.nodes.push_back(n);
    if (!part.nodes.empty()) copyGraphClipboard(kClipboardTag, part.toJson());
}

std::set<CanvasNodeId> SoundGraphEditor::paste(float x, float y) {
    nlohmann::json j;
    std::set<CanvasNodeId> added;
    if (!readGraphClipboard(kClipboardTag, j)) return added;
    SoundGraphDesc part = SoundGraphDesc::fromJson(j);
    std::map<std::string, std::string> names;
    float x0 = 1e9f, y0 = 1e9f;
    for (const SoundNode& n : part.nodes) x0 = std::min(x0, n.x), y0 = std::min(y0, n.y);
    const size_t first = graph_.nodes.size();
    for (const SoundNode& n : part.nodes) {
        SoundNode& made = graph_.add(n.type);
        const std::string id = made.id;
        made = n;
        made.id = id;
        made.x += x - x0, made.y += y - y0;
        names[n.id] = id;
        added.insert(idOf(id));
    }
    for (size_t i = first; i < graph_.nodes.size(); ++i)
        for (auto& [input, links] : graph_.nodes[i].inputs) {
            std::erase_if(links, [&](const SoundLink& l) { return !names.count(l.from); });
            for (SoundLink& l : links) l.from = names[l.from];
        }
    changed();
    collect();
    return added;
}

// ------------------------------------------------------------------------------------ adding nodes

void SoundGraphEditor::addNode(const std::string& type, float x, float y, CanvasPin pin) {
    SoundNode& made = graph_.add(type);
    made.x = x, made.y = y;
    const std::string id = made.id;
    const SoundNodeInfo* info = findSoundNode(type);
    if (const auto it = items_.find(pin.node); pin.valid() && it != items_.end()) {
        const std::string other = graph_.nodes[static_cast<size_t>(it->second.node)].id;
        if (pin.output) {
            if (info && info->inputCount > 0) graph_.link(other, id, info->inputs[0].id);
        } else {
            graph_.link(id, other, it->second.ins[static_cast<size_t>(pin.port)].input);
        }
    }
    canvas_.selection() = {idOf(id)};
    changed();
    collect();
}

void SoundGraphEditor::drawSearch() {
    std::vector<NodeSearchEntry> entries;
    std::vector<const SoundNodeInfo*> types;
    const CanvasPin pin = search_.pin();
    for (const SoundNodeInfo& n : soundNodeTypes()) {
        if (std::strcmp(n.type, "output") == 0) continue;
        if (pin.valid() && pin.output && n.inputCount == 0) continue;
        entries.push_back({tr(n.name), tr(n.category), tr(n.description), {n.name, n.type}, n.type});
        types.push_back(&n);
    }
    const int picked = search_.draw("##soundnodes", entries, false);
    if (picked >= 0) addNode(types[static_cast<size_t>(picked)]->type, search_.x(), search_.y(), pin);
}

// ------------------------------------------------------------------------------------ the panel

void SoundGraphEditor::drawNodePanel(SoundNode& node, const Item& item) {
    const float fs = ImGui::GetFontSize();
    const SoundNodeInfo* info = findSoundNode(node.type);
    ImGui::PushID(node.id.c_str());
    ImGui::TextUnformatted(info ? tr(info->name) : node.type.c_str());
    if (info) ui::hint(tr(info->description));
    for (const SoundGraphIssue& i : shown_.issues)
        if (i.node == node.id) ui::helpBox(i.text.c_str(), 1);
    ImGui::Separator();
    if (!info) {
        ImGui::PopID();
        return;
    }
    const float width = std::max(fs * 7.0f, ImGui::GetContentRegionAvail().x - fs * 8.0f);
    if (item.text) edited_ |= textWidget(node, *info, info->flags & kNodeFormula ? ImGui::GetContentRegionAvail().x : width, true);
    if (info->flags & kNodeFormula && ImGui::TreeNode(tr("What a formula knows"))) {
        for (const auto& [name, help] : formulaHelp()) {
            ImGui::TextColored(ui::colorVec(ui::Role::Accent), "%s", name.c_str());
            if (!help.empty()) ImGui::SameLine(), ImGui::TextWrapped("%s", tr(help.c_str()));
        }
        ImGui::TreePop();
    }
    if (info->flags & kNodePoints) {
        float hi = 1.0f, lo = 0.0f, end = std::max(0.1f, graph_.length);
        for (const auto& [t, v] : node.points) hi = std::max(hi, v), lo = std::min(lo, v), end = std::max(end, t);
        ui::CurveRange range{0.0f, end, lo, hi};
        edited_ |= ui::curveEditor("curve", node.points, range, NAN, ImVec2(ImGui::GetContentRegionAvail().x, fs * 9.0f));
        ui::hint(tr("Double-click: a new point, right-click: remove it. The highest value a point may have is set below."));
        int remove = -1;
        for (size_t i = 0; i < node.points.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            float pair[2] = {node.points[i].first, node.points[i].second};
            ImGui::SetNextItemWidth(fs * 11.0f);
            if (ImGui::DragFloat2("##point", pair, 0.01f, 0.0f, 0.0f, "%.3f")) node.points[i] = {std::max(0.0f, pair[0]), pair[1]}, edited_ = true;
            ImGui::SameLine();
            if (ui::iconButton("remove", ui::Icon::Close, tr("Remove"))) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) node.points.erase(node.points.begin() + remove), edited_ = true;
        if (!ImGui::IsAnyItemActive()) std::stable_sort(node.points.begin(), node.points.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    for (const ParamInfo& p : item.params) {
        ImGui::PushID(p.id);
        const std::vector<SoundLink>* wired = node.links(p.id);
        ImGui::BeginDisabled(wired != nullptr);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        float value = node.param(p.id, p.defaultValue);
        if (audioui::canvasParam(p, value, ImVec2(at.x, at.y + ImGui::GetFrameHeight() * 0.5f), width)) node.setParam(p.id, value), edited_ = true;
        ImGui::EndDisabled();
        ImGui::SetCursorScreenPos(ImVec2(at.x + width + 6.0f, at.y));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr(p.name));
        if (wired && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Set by what is wired into it."));
        ImGui::PopID();
    }
    // how loud each sound comes in
    for (auto& [input, links] : node.inputs)
        for (SoundLink& l : links) {
            if (links.size() < 2 && l.gain == 1.0f && std::any_of(item.ins.begin(), item.ins.end(), [&, name = input](const Port& p) { return p.input == name && p.param < 0; }) && node.inputs.size() < 2) continue;
            const SoundNode* from = graph_.find(l.from);
            const SoundNodeInfo* source = from ? findSoundNode(from->type) : nullptr;
            ImGui::PushID((input + "/" + l.from).c_str());
            ImGui::SetNextItemWidth(width);
            edited_ |= ImGui::DragFloat("##gain", &l.gain, 0.01f, 0.0f, 0.0f, "x %.3f");
            ImGui::SameLine();
            ImGui::TextUnformatted(trf("{} into {}", source ? tr(source->name) : l.from.c_str(), input).c_str());
            ImGui::PopID();
        }
    ImGui::PopID();
}

void SoundGraphEditor::drawGraphPanel() {
    const float fs = ImGui::GetFontSize();
    ImGui::TextUnformatted(tr("The sound"));
    ImGui::Separator();
    ImGui::PushItemWidth(fs * 8);
    bool whole = graph_.length <= 0.0f;
    if (ImGui::Checkbox(tr("Until it is silent"), &whole)) graph_.length = whole ? 0.0f : std::max(0.1f, shown_.analysis.seconds), edited_ = true;
    if (!whole) {
        edited_ |= ImGui::DragFloat(tr("Length (s)"), &graph_.length, 0.01f, 0.01f, 600.0f, "%.2f");
        graph_.length = std::max(0.01f, graph_.length);
    }
    bool stereo = graph_.channels == 2;
    if (ImGui::Checkbox(tr("Stereo"), &stereo)) graph_.channels = stereo ? 2 : 1, edited_ = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Sounds placed in the world are best mono."));
    edited_ |= ImGui::Checkbox(tr("Seamless loop"), &graph_.loop);
    if (graph_.loop) edited_ |= ImGui::DragFloat(tr("Blend (s)"), &graph_.loopFade, 0.01f, 0.0f, 30.0f, "%.2f");
    int seed = static_cast<int>(graph_.seed);
    if (ImGui::InputInt(tr("Take"), &seed)) graph_.seed = static_cast<uint32_t>(std::max(0, seed)), edited_ = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Another number: another random take of the same sound."));
    edited_ |= ImGui::DragFloat(tr("Key held (s)"), &graph_.hold, 0.01f, 0.0f, 600.0f, graph_.hold > 0.0f ? "%.2f" : tr("to the end"));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Envelopes go to their release after this time."));
    edited_ |= ImGui::SliderInt(tr("Its key"), &graph_.rootKey, 0, 127, audioui::noteName(graph_.rootKey).c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Played as an instrument, this key gives the frequencies as they are written."));
    edited_ |= ImGui::Checkbox(tr("Normalize"), &graph_.normalize);
    if (graph_.normalize) edited_ |= ImGui::DragFloat(tr("Peak (dB)"), &graph_.peakDb, 0.1f, -40.0f, 0.0f, "%.1f");
    edited_ |= ImGui::DragFloat(tr("Fade out (s)"), &graph_.fadeOut, 0.001f, 0.0f, 30.0f, "%.3f");
    int quality = graph_.oversample == 1 ? 0 : graph_.oversample == 2 ? 1 : 2;
    const char* const kQuality[] = {TR_NOOP("Fast"), TR_NOOP("Good"), TR_NOOP("Best")};
    if (audioui::combo(tr("Quality"), quality, kQuality, 3)) graph_.oversample = 1 << quality, edited_ = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Higher: distorted and very high sounds are cleaner, and it takes longer to make."));
    ImGui::SeparatorText(tr("Macros"));
    ui::hint(tr("Your own knobs: wire a Macro node to whatever it should turn. An instrument track can move the first eight."));
    int remove = -1;
    for (size_t i = 0; i < graph_.macros.size(); ++i) {
        SoundMacro& m = graph_.macros[i];
        ImGui::PushID(static_cast<int>(i));
        const std::string old = m.name;
        ImGui::SetNextItemWidth(fs * 7);
        if (audioui::inputText("##name", m.name)) {
            for (SoundNode& n : graph_.nodes)
                if (n.type == "macro" && n.text == old) n.text = m.name;
            edited_ = true;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(fs * 7);
        edited_ |= ImGui::SliderFloat("##value", &m.value, m.min, m.max, "%.3g");
        ImGui::SameLine();
        if (ui::iconButton("remove", ui::Icon::Close, tr("Remove"))) remove = static_cast<int>(i);
        float range[2] = {m.min, m.max};
        ImGui::SetNextItemWidth(fs * 14.4f);
        if (ImGui::DragFloat2("##range", range, 0.1f, 0.0f, 0.0f, "%.3g")) m.min = std::min(range[0], range[1]), m.max = std::max(range[0], range[1]), m.value = std::clamp(m.value, m.min, m.max), edited_ = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Its lowest and highest value"));
        ImGui::PopID();
    }
    if (remove >= 0) graph_.macros.erase(graph_.macros.begin() + remove), edited_ = true;
    if (ui::button(tr("New macro"), ui::Icon::Plus)) {
        SoundMacro m;
        m.name = "Macro " + std::to_string(graph_.macros.size() + 1);
        graph_.macros.push_back(m);
        edited_ = true;
    }
    ImGui::PopItemWidth();
    for (const SoundGraphIssue& i : shown_.issues)
        if (i.node.empty()) ui::helpBox(i.text.c_str(), 1);
}

void SoundGraphEditor::drawPanel() {
    const auto it = canvas_.selection().size() == 1 ? items_.find(*canvas_.selection().begin()) : items_.end();
    if (it != items_.end() && it->second.node < static_cast<int>(graph_.nodes.size())) drawNodePanel(graph_.nodes[static_cast<size_t>(it->second.node)], Item(it->second));
    else drawGraphPanel();
}

// ------------------------------------------------------------------------------------ the sound and the keyboard

void SoundGraphEditor::drawSound(float height) {
    const float fs = ImGui::GetFontSize();
    const SoundAnalysis& a = shown_.analysis;
    if (shown_.sound) {
        std::string text = trf("{:.2f} s   {:.1f} LUFS   brightness {:.0f} Hz", a.seconds, a.loudness, a.centroid);
        if (a.pitch > 0.0f) text += "   " + trf("pitch {:.0f} Hz ({})", a.pitch, audioui::noteName(static_cast<int>(std::lround(69.0f + 12.0f * std::log2(a.pitch / 440.0f)))));
        if (shown_.generation != generation_) text += std::string("   ") + tr("making it ...");
        ImGui::TextDisabled("%s", text.c_str());
    } else {
        ImGui::TextDisabled("%s", shown_.generation == generation_ ? tr("Nothing reaches the output.") : tr("making it ..."));
    }
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, std::max(fs * 2.0f, height - fs * 1.6f));
    ImGui::InvisibleButton("wave", size);
    if (ImGui::IsItemClicked()) play();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Click: play it (Space)"));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    dl->AddRectFilled(p0, p1, ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Frame));
    if (shown_.sound && !shown_.peaks.empty()) {
        Waveform wave;
        wave.peaks = shown_.peaks;
        wave.framesPerPeak = kPeakFrames;
        wave.sampleRate = shown_.sound->sampleRate;
        wave.seconds = a.seconds;
        WaveformCache::draw(dl, wave, p0, p1, 0.0f, a.seconds, ui::color(ui::Role::Waveform, 0.9f));
        if (preview_ && AudioEngine::instance().playing(preview_) && a.seconds > 0.0f) {
            const float t = AudioEngine::instance().timelinePosition(preview_);
            const float x = p0.x + (graph_.loop ? std::fmod(std::max(0.0f, t), a.seconds) : t) / a.seconds * size.x;
            if (t >= 0.0f && x <= p1.x) dl->AddLine(ImVec2(x, p0.y), ImVec2(x, p1.y), ui::color(ui::Role::Playhead), 1.5f);
        }
    }
}

void SoundGraphEditor::drawToolbar() {
    if (!ui::beginToolbar("toolbar")) return;
    ui::toolbarText(pathToUtf8(path_.stem()).c_str(), false);
    ui::toolbarSeparator();
    const bool playing = preview_ && AudioEngine::instance().playing(preview_);
    if (ui::toolbarButton("play", playing ? ui::Icon::Stop : ui::Icon::Play, playing ? tr("Stop") : tr("Play"), tr("Space"))) {
        if (playing) AudioEngine::instance().stop(preview_, true), preview_ = 0;
        else play();
    }
    if (ui::toolbarToggle("auto", ui::Icon::Refresh, tr("Play every change"), auto_, tr("Hear the sound again after every edit"))) auto_ = !auto_;
    if (ui::toolbarButton("take", ui::Icon::Sort, tr("New take"), tr("Another random take of the same sound"))) ++graph_.seed, playWhenReady_ = true, changed();
    ui::toolbarSeparator();
    if (ui::toolbarDropdown("start", ui::Icon::File, tr("Start from"), tr("Ready-made sounds: they replace this graph (Ctrl+Z brings it back)"))) ImGui::OpenPopup("presets");
    if (ImGui::BeginPopup("presets")) {
        std::vector<std::string> categories;
        for (const SoundGraphPreset& p : soundGraphPresets())
            if (std::find(categories.begin(), categories.end(), p.category) == categories.end()) categories.emplace_back(p.category);
        for (const std::string& c : categories) {
            if (!ImGui::BeginMenu(tr(c.c_str()))) continue;
            for (const SoundGraphPreset& p : soundGraphPresets())
                if (c == p.category && ImGui::MenuItem(tr(p.name))) {
                    graph_ = SoundGraphDesc::fromJson(nlohmann::json::parse(p.json));
                    graph_.layout(true);
                    canvas_.selection().clear();
                    framed_ = false;
                    playWhenReady_ = true;
                    changed();
                }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Empty (a tone)"))) graph_ = SoundGraphDesc::starter(), canvas_.selection().clear(), framed_ = false, changed();
        ImGui::EndPopup();
    }
    if (ui::toolbarButton("arrange", ui::Icon::Grid, tr("Arrange"), tr("Places the nodes in columns from left to right"))) graph_.layout(true), framed_ = false, changed(false);
    if (ui::toolbarToggle("keys", ui::Icon::Audio, tr("Keyboard"), keysOpen_, tr("Play the graph as an instrument"))) keysOpen_ = !keysOpen_;
    ui::toolbarSeparator();
    if (ui::toolbarButton("wav", ui::Icon::File, tr("Save as .wav"), tr("Writes the sound next to the graph (a game does not need it: builds make the sound themselves)")) && shown_.sound) {
        const fs::path file = audioui::uniqueFile(path_.parent_path(), pathToUtf8(path_.stem()), ".wav");
        std::string error;
        if (writeWavFile(file, shown_.sound->samples.data(), shown_.sound->frames, shown_.sound->channels, shown_.sound->sampleRate, 24, &error)) context_->refreshAssets(), logInfo("{}", trf("Wrote {}", pathToUtf8(file.filename())));
        else logError("{}", error);
    }
    if (ui::toolbarButton("save", ui::Icon::Check, tr("Save"), "Ctrl+S")) doc_.save();
    ui::endToolbar();
}

void SoundGraphEditor::draw() {
    if (!loaded_) {
        ui::emptyState(tr("Open a sound graph"), error_.empty() ? tr("Double-click one in the Project window, or make one: Create > Sound Graph.") : error_.c_str(), ui::Icon::Audio);
        return;
    }
    if (preview_ && !AudioEngine::instance().playing(preview_)) preview_ = 0;
    takeRender();
    const float fs = ImGui::GetFontSize();
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    drawToolbar();
    collect();
    edited_ = false;
    const float below = fs * 7.0f + (keysOpen_ ? fs * 8.0f : 0.0f);
    const float height = std::max(fs * 10.0f, ImGui::GetContentRegionAvail().y - below - ImGui::GetStyle().ItemSpacing.y);
    const float panelW = std::clamp(ImGui::GetContentRegionAvail().x * 0.27f, fs * 17.0f, fs * 26.0f);
    if (ImGui::BeginChild("canvas", ImVec2(std::max(fs * 16.0f, ImGui::GetContentRegionAvail().x - panelW - ImGui::GetStyle().ItemSpacing.x), height), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        canvas_.draw(*this, view_, focused && !(keysOpen_ && keyboard_.computerKeys));
        if (!framed_ && canvas_.canvasMax().x > canvas_.canvasMin().x + 60.0f && !graph_.nodes.empty() && canvas_.layout(idOf(graph_.nodes.front().id))) canvas_.frame(view_, false), view_.zoom = std::min(view_.zoom, 1.0f), framed_ = true;
        drawSearch();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("panel", ImVec2(0, height), ImGuiChildFlags_Borders)) drawPanel();
    ImGui::EndChild();
    if (edited_) changed();
    drawSound(fs * 6.0f);
    if (keysOpen_) {
        EffectElement instrument;
        instrument.id = "inst";
        instrument.plugin = "me.soundgraph";
        instrument.state = {{"desc", graph_.toJson()}};
        if (!ImGui::IsAnyMouseDown() || !keys_.running()) keys_.use(instrument);
        audioui::keyboardControls(keyboard_);
        for (const audioui::KeyPress& k : audioui::keyboard("keys", keyboard_, ImVec2(ImGui::GetContentRegionAvail().x, std::max(fs * 3.0f, ImGui::GetContentRegionAvail().y)), focused)) keys_.press(k.key, k.velocity);
        keys_.update();
    } else {
        keys_.stop();
    }
    if (focused && !ImGui::GetIO().WantTextInput && !search_.isOpen() && ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        if (preview_) AudioEngine::instance().stop(preview_, true), preview_ = 0;
        else play();
    }
}

void SoundGraphEditor::drawWindow(EditorContext& context, bool& open, bool focus) {
    context_ = &context;
    ImGui::SetNextWindowSize(ImVec2(1180, 760), ImGuiCond_FirstUseEver);
    if (focus) ImGui::SetNextWindowFocus();
    if (ImGui::Begin(doc_.title(tr("Sound Graph"), "SoundGraph").c_str(), &open)) {
        doc_.handleShortcuts();
        draw();
    } else {
        stopPreview();
    }
    ImGui::End();
    if (!open && doc_.dirty()) {
        open = true;
        doc_.guard([&open] { open = false; });
    }
    if (!open) stopPreview();
    doc_.endFrame();
    doc_.drawGuard();
}

}  // namespace me::editor

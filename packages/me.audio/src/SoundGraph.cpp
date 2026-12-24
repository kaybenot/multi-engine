#include "me/audio/SoundGraph.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>

#include <nlohmann/json.hpp>

#include "CurveJson.h"
#include "SoundNodes.h"
#include "me/audio/AudioEvent.h"
#include "me/core/Hash.h"
#include "me/core/VirtualFiles.h"

namespace me::audio {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr float kLongest = 30.0f;  // seconds of a sound whose length is 0 (until it is silent)

template <class T>
T valueOf(const json& j, const char* key, T fallback) {
    if (!j.is_object()) return fallback;
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    if constexpr (std::is_same_v<T, std::string>) {
        return it->is_string() ? it->get<std::string>() : fallback;
    } else if constexpr (std::is_same_v<T, bool>) {
        return it->is_boolean() ? it->get<bool>() : fallback;
    } else {
        return it->is_number() ? it->get<T>() : fallback;
    }
}

float keyToHz(float key) { return 440.0f * std::exp2((key - 69.0f) / 12.0f); }

}  // namespace

// ------------------------------------------------------------------------------------ the file

float SoundNode::param(std::string_view name, float fallback) const {
    for (const auto& [k, v] : params)
        if (k == name) return v;
    return fallback;
}

void SoundNode::setParam(std::string_view name, float value) {
    for (auto& [k, v] : params)
        if (k == name) {
            v = value;
            return;
        }
    params.emplace_back(std::string(name), value);
}

const std::vector<SoundLink>* SoundNode::links(std::string_view input) const {
    for (const auto& [k, l] : inputs)
        if (k == input && !l.empty()) return &l;
    return nullptr;
}

std::vector<SoundLink>& SoundNode::wire(std::string_view input) {
    for (auto& [k, l] : inputs)
        if (k == input) return l;
    return inputs.emplace_back(std::string(input), std::vector<SoundLink>{}).second;
}

std::vector<ParamInfo> SoundNode::paramInfos() const {
    const SoundNodeInfo* info = findSoundNode(type);
    if (!info) return {};
    if (info->flags & kNodeEffect) {
        const PluginFactory* f = findPlugin(text);
        return f ? std::vector<ParamInfo>(f->info->params, f->info->params + f->info->paramCount) : std::vector<ParamInfo>{};
    }
    return std::vector<ParamInfo>(info->params, info->params + info->paramCount);
}

SoundNode* SoundGraphDesc::find(std::string_view id) {
    for (SoundNode& n : nodes)
        if (n.id == id) return &n;
    return nullptr;
}
const SoundNode* SoundGraphDesc::find(std::string_view id) const { return const_cast<SoundGraphDesc*>(this)->find(id); }

SoundNode& SoundGraphDesc::add(std::string_view type) {
    SoundNode n;
    n.type = std::string(type);
    const std::string stem = type == "output" ? "out" : n.type;
    if (type == "output" && !find(stem)) n.id = stem;
    for (int k = 1; n.id.empty() || find(n.id); ++k) n.id = stem + std::to_string(k);
    if (type == "curve") n.curve = Curve::lines({{0.0f, 0.0f}, {0.1f, 1.0f}, {0.5f, 0.0f}});
    if (type == "formula") n.text = "osc(f * t) * decay(t, 0.3)";
    if (type == "effect") n.text = "me.reverb";
    if (type == "macro") {
        if (macros.empty()) macros.push_back({"Amount", 0.0f, 1.0f, 0.5f});
        n.text = macros.front().name;
    }
    return nodes.emplace_back(std::move(n));
}

void SoundGraphDesc::remove(std::string_view id) {
    const std::string gone(id);
    std::erase_if(nodes, [&](const SoundNode& n) { return n.id == gone; });
    for (SoundNode& n : nodes) {
        for (auto& [input, links] : n.inputs) std::erase_if(links, [&](const SoundLink& l) { return l.from == gone; });
        std::erase_if(n.inputs, [](const auto& i) { return i.second.empty(); });
    }
}

bool SoundGraphDesc::reaches(std::string_view from, std::string_view to) const {
    if (from == to) return true;
    std::vector<std::string> open{std::string(from)}, seen = open;
    while (!open.empty()) {
        const std::string at = open.back();
        open.pop_back();
        for (const SoundNode& n : nodes) {
            const SoundNodeInfo* info = findSoundNode(n.type);
            for (const auto& [input, links] : n.inputs)
                for (const SoundLink& l : links) {
                    if (l.from != at) continue;
                    if (info && (info->flags & kNodeBreaksLoop) && input == "in") continue;  // it hears this block's sound in the next one
                    if (n.id == to) return true;
                    if (std::find(seen.begin(), seen.end(), n.id) == seen.end()) seen.push_back(n.id), open.push_back(n.id);
                }
        }
    }
    return false;
}

bool SoundGraphDesc::link(std::string_view from, std::string_view to, std::string_view input, float gain) {
    const SoundNode* source = find(from);
    SoundNode* target = find(to);
    if (!source || !target || source->type == "output") return false;
    const SoundNodeInfo* info = findSoundNode(target->type);
    if (!info) return false;
    bool known = false;
    for (int i = 0; i < info->inputCount; ++i) known = known || input == info->inputs[i].id;
    for (const ParamInfo& p : target->paramInfos()) known = known || (p.modulatable && input == p.id);
    if (!known) return false;
    const bool breaks = (info->flags & kNodeBreaksLoop) && input == "in";
    if (!breaks && reaches(to, from)) return false;
    std::vector<SoundLink>& links = target->wire(input);
    for (SoundLink& l : links)
        if (l.from == from) {
            l.gain = gain;
            return true;
        }
    links.push_back({std::string(from), gain});
    return true;
}

void SoundGraphDesc::layout(bool all) {
    if (!all && std::any_of(nodes.begin(), nodes.end(), [](const SoundNode& n) { return n.x != 0.0f || n.y != 0.0f; })) {
        // (only new nodes: below the others)
        float bottom = 0.0f;
        for (const SoundNode& n : nodes) bottom = std::max(bottom, n.y);
        float x = 40.0f;
        for (SoundNode& n : nodes)
            if (n.x == 0.0f && n.y == 0.0f) n.x = x, n.y = bottom + 240.0f, x += 300.0f;
        return;
    }
    // columns by how far a node is from the end, so that a modulator stands next to what it moves
    std::map<std::string, int> column;
    int deepest = 0;
    for (size_t pass = 0; pass < nodes.size(); ++pass) {
        bool moved = false;
        for (const SoundNode& n : nodes)
            for (const auto& [input, links] : n.inputs)
                for (const SoundLink& l : links) {
                    if (!find(l.from) || (find(l.from)->type == "delay" && reaches(n.id, l.from))) continue;
                    int& c = column[l.from];
                    if (c < column[n.id] + 1 && column[n.id] + 1 <= static_cast<int>(nodes.size())) c = column[n.id] + 1, moved = true;
                    deepest = std::max(deepest, c);
                }
        if (!moved) break;
    }
    std::map<int, float> rows;
    for (SoundNode& n : nodes) {
        const int c = column[n.id];
        n.x = 40.0f + 300.0f * static_cast<float>(deepest - c);  // (room for longer names in other languages)
        n.y = 40.0f + rows[c];
        rows[c] += 70.0f + 24.0f * static_cast<float>(1 + n.paramInfos().size() + static_cast<size_t>(findSoundNode(n.type) ? findSoundNode(n.type)->inputCount : 0));
    }
}

std::vector<AssetId> SoundGraphDesc::sounds() const {
    std::vector<AssetId> out;
    for (const SoundNode& n : nodes)
        if (const SoundNodeInfo* info = findSoundNode(n.type); info && (info->flags & kNodeSound) && n.sound && std::find(out.begin(), out.end(), n.sound) == out.end()) out.push_back(n.sound);
    return out;
}

json SoundGraphDesc::toJson() const {
    json list = json::array();
    for (const SoundNode& n : nodes) {
        json j{{"id", n.id}, {"type", n.type}};
        const SoundNodeInfo* info = findSoundNode(n.type);
        if (!n.params.empty()) {
            json p = json::object();
            const std::vector<ParamInfo> infos = n.paramInfos();
            for (const auto& [name, value] : n.params) {
                p[name] = value;
                for (const ParamInfo& i : infos) {  // choices by their name: a file people and assistants can read
                    if (name != i.id) continue;
                    const int index = static_cast<int>(std::lround(value));
                    if (i.type == ParamType::Choice && index >= 0 && index < i.choiceCount) p[name] = i.choices[index];
                    if (i.type == ParamType::Toggle) p[name] = value > 0.5f;
                }
            }
            j["params"] = p;
        }
        json in = json::object();
        for (const auto& [input, links] : n.inputs) {
            json l = json::array();
            for (const SoundLink& k : links) l.push_back(k.gain == 1.0f ? json(k.from) : json{{"from", k.from}, {"gain", k.gain}});
            if (!l.empty()) in[input] = l.size() == 1 && l[0].is_string() ? l[0] : l;
        }
        if (!in.empty()) j["in"] = in;
        if (info && (info->flags & kNodeFormula)) j["formula"] = n.text;
        if (info && (info->flags & kNodeEffect)) j["effect"] = n.text;
        if (info && (info->flags & kNodeMacro)) j["macro"] = n.text;
        if (n.sound) j["sound"] = AssetDatabase::idToString(n.sound);
        if (!n.curve.empty()) j["points"] = curveToJson(n.curve);
        if (n.x != 0.0f || n.y != 0.0f) j["pos"] = {n.x, n.y};
        list.push_back(std::move(j));
    }
    json j{{"version", 1}, {"length", length}, {"channels", channels}, {"seed", seed}, {"normalize", normalize}, {"nodes", list}};
    if (rootKey != 69) j["rootKey"] = rootKey;
    if (hold > 0.0f) j["hold"] = hold;
    if (loop) j["loop"] = true, j["loopFade"] = loopFade;
    if (peakDb != -1.0f) j["peakDb"] = peakDb;
    if (fadeOut != 0.005f) j["fadeOut"] = fadeOut;
    if (oversample != 2) j["oversample"] = oversample;
    if (!macros.empty()) {
        json m = json::array();
        for (const SoundMacro& k : macros) m.push_back({{"name", k.name}, {"min", k.min}, {"max", k.max}, {"value", k.value}});
        j["macros"] = m;
    }
    return j;
}

SoundGraphDesc SoundGraphDesc::fromJson(const json& j) {
    SoundGraphDesc d;
    if (!j.is_object()) return d;
    d.length = std::max(0.0f, valueOf(j, "length", d.length));
    d.channels = std::clamp(valueOf(j, "channels", d.channels), 1, 2);
    d.seed = static_cast<uint32_t>(valueOf<int64_t>(j, "seed", 1));
    d.rootKey = std::clamp(valueOf(j, "rootKey", d.rootKey), 0, 127);
    d.hold = std::max(0.0f, valueOf(j, "hold", d.hold));
    d.loop = valueOf(j, "loop", d.loop);
    d.loopFade = std::max(0.0f, valueOf(j, "loopFade", d.loopFade));
    d.normalize = valueOf(j, "normalize", d.normalize);
    d.peakDb = std::min(0.0f, valueOf(j, "peakDb", d.peakDb));
    d.fadeOut = std::max(0.0f, valueOf(j, "fadeOut", d.fadeOut));
    d.oversample = valueOf(j, "oversample", d.oversample) >= 4 ? 4 : valueOf(j, "oversample", d.oversample) >= 2 ? 2 : 1;
    if (const auto it = j.find("macros"); it != j.end() && it->is_array())
        for (const json& mj : *it) {
            SoundMacro m;
            m.name = valueOf<std::string>(mj, "name", "");
            m.min = valueOf(mj, "min", 0.0f);
            m.max = valueOf(mj, "max", 1.0f);
            if (m.max < m.min) std::swap(m.min, m.max);
            m.value = std::clamp(valueOf(mj, "value", 0.5f * (m.min + m.max)), m.min, m.max);
            if (!m.name.empty()) d.macros.push_back(std::move(m));
        }
    if (const auto it = j.find("nodes"); it != j.end() && it->is_array())
        for (const json& nj : *it) {
            if (!nj.is_object()) continue;
            SoundNode n;
            n.id = valueOf<std::string>(nj, "id", "");
            n.type = valueOf<std::string>(nj, "type", "");
            n.text = valueOf<std::string>(nj, "formula", valueOf<std::string>(nj, "effect", valueOf<std::string>(nj, "macro", "")));
            n.sound = AssetDatabase::idFromString(valueOf<std::string>(nj, "sound", ""));
            const std::vector<ParamInfo> infos = n.paramInfos();
            std::string shape;  // of a curve's points, a parameter before keys had it: "Straight", "Smooth", "Steps" or its number
            if (const auto p = nj.find("params"); p != nj.end() && p->is_object())
                for (auto v = p->begin(); v != p->end(); ++v) {
                    if (n.type == "curve" && v.key() == "shape") {
                        if (v->is_string()) shape = v->get<std::string>();
                        else if (v->is_number()) shape = v->get<float>() == 1.0f ? "smooth" : v->get<float>() == 2.0f ? "steps" : "";
                        for (char& c : shape) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        continue;
                    }
                    if (v->is_number()) n.params.emplace_back(v.key(), v->get<float>());
                    else if (v->is_boolean()) n.params.emplace_back(v.key(), v->get<bool>() ? 1.0f : 0.0f);
                    else if (v->is_string())
                        for (const ParamInfo& i : infos)
                            if (v.key() == i.id)
                                for (int c = 0; c < i.choiceCount; ++c)
                                    if (v->get<std::string>() == i.choices[c]) n.params.emplace_back(v.key(), static_cast<float>(c));
                }
            if (const auto in = nj.find("in"); in != nj.end() && in->is_object())
                for (auto i = in->begin(); i != in->end(); ++i) {
                    std::vector<SoundLink> links;
                    for (const json& l : i->is_array() ? *i : json::array({*i})) {
                        SoundLink k;
                        if (l.is_string()) k.from = l.get<std::string>();
                        else k.from = valueOf<std::string>(l, "from", ""), k.gain = valueOf(l, "gain", 1.0f);
                        if (!k.from.empty()) links.push_back(std::move(k));
                    }
                    if (!links.empty()) n.inputs.emplace_back(i.key(), std::move(links));
                }
            if (const auto p = nj.find("points"); p != nj.end()) n.curve = curveOfPoints(*p, shape);
            if (const auto p = nj.find("pos"); p != nj.end() && p->is_array() && p->size() == 2 && (*p)[0].is_number() && (*p)[1].is_number()) n.x = (*p)[0].get<float>(), n.y = (*p)[1].get<float>();
            d.nodes.push_back(std::move(n));
        }
    // ids: made for nodes without one, made unique for two of the same
    for (size_t i = 0; i < d.nodes.size(); ++i) {
        SoundNode& n = d.nodes[i];
        auto taken = [&](const std::string& id) {
            for (size_t k = 0; k < d.nodes.size(); ++k)
                if (k != i && d.nodes[k].id == id) return true;
            return false;
        };
        const std::string stem = n.type.empty() ? std::string("node") : n.type;
        if (n.id.empty() || (taken(n.id) && d.find(n.id) != &n))
            for (int k = 1;; ++k)
                if (const std::string id = stem + std::to_string(k); !taken(id)) {
                    n.id = id;
                    break;
                }
    }
    return d;
}

SoundGraphDesc SoundGraphDesc::starter() {
    SoundGraphDesc d;
    d.length = 0.6f;
    const std::string osc = d.add("osc").id, env = d.add("env").id, vca = d.add("multiply").id, out = d.add("output").id;
    d.find(env)->setParam("decay", 0.5f);
    d.link(osc, vca, "a");
    d.link(env, vca, "b");
    d.link(vca, out, "in");
    d.layout(true);
    return d;
}

bool readSoundGraph(const fs::path& file, SoundGraphDesc& out, std::string* error) {
    json j;
    if (!readJsonFile(file, j)) {
        if (error) *error = "cannot read " + file.generic_string();
        return false;
    }
    out = SoundGraphDesc::fromJson(j);
    return true;
}

bool writeSoundGraph(const fs::path& file, const SoundGraphDesc& desc, std::string* error) {
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << desc.toJson().dump(2) << '\n';
    if (!out) {
        if (error) *error = "cannot write " + file.generic_string();
        return false;
    }
    return true;
}

void describeSoundNodes(json& out) {
    out = json::array();
    for (const SoundNodeInfo& n : soundNodeTypes()) {
        json j{{"type", n.type}, {"category", n.category}, {"description", n.description}};
        json in = json::array();
        for (int i = 0; i < n.inputCount; ++i) in.push_back(n.inputs[i].id);
        if (!in.empty()) j["inputs"] = in;
        json params = json::object();
        for (int i = 0; i < n.paramCount; ++i) {
            const ParamInfo& p = n.params[i];
            if (p.type == ParamType::Choice) {
                json names = json::array();
                for (int c = 0; c < p.choiceCount; ++c) names.push_back(p.choices[c]);
                params[p.id] = {{"choices", names}, {"default", p.choices[static_cast<int>(p.defaultValue)]}};
            } else if (p.type == ParamType::Toggle) {
                params[p.id] = {{"default", p.defaultValue > 0.5f}};
            } else {
                params[p.id] = {{"min", p.min}, {"max", p.max}, {"default", p.defaultValue}};
                if (*p.unit) params[p.id]["unit"] = p.unit;
            }
            if (!p.modulatable) params[p.id]["wire"] = false;
        }
        if (!params.empty()) j["params"] = params;
        if (n.flags & kNodeFormula) j["needs"] = "formula: an expression";
        if (n.flags & kNodeSound) j["needs"] = "sound: the asset id of a sound";
        if (n.flags & kNodePoints) j["needs"] = "points: [[seconds, value], ...], joined by straight lines; with params.shape 'Smooth' or 'Steps' eased or held; or keys as in audio_event";
        if (n.flags & kNodeEffect) j["needs"] = "effect: the id of an effect plugin (audio_plugins); its parameters are the node's";
        if (n.flags & kNodeMacro) j["needs"] = "macro: the name of one of the graph's macros";
        out.push_back(std::move(j));
    }
}

// ------------------------------------------------------------------------------------ running it

struct SoundGraphProgram::Impl {
    struct Link {
        int from = 0;
        float gain = 1.0f;
    };
    struct Input {
        std::vector<Link> links;
        float value = 0.0f;  // of a parameter that is not wired
    };
    struct Node {
        SoundNode desc;
        std::vector<Input> inputs, params;
        SoundKernelSetup setup;
        bool feeds = false;  // it breaks loops: it takes its input after every node ran
    };
    std::vector<Node> nodes;  // in the order they run
    std::vector<int> index;   // node of the description -> node here (-1: left out)
    int output = -1;
    uint32_t rate = 48000;
    uint32_t seed = 1;
    int rootKey = 69;
    bool stereo = false;
    std::vector<SoundMacro> macros;
};

SoundGraphProgram::SoundGraphProgram() : impl_(std::make_unique<Impl>()) {}
SoundGraphProgram::~SoundGraphProgram() = default;

std::shared_ptr<const SoundGraphProgram> SoundGraphProgram::build(const SoundGraphDesc& desc, uint32_t sampleRate, const SoundLoader& loader,
                                                                  std::vector<SoundGraphIssue>* issues) {
    std::shared_ptr<SoundGraphProgram> program(new SoundGraphProgram);
    Impl& p = *program->impl_;
    p.rate = std::max<uint32_t>(1000, sampleRate);
    p.seed = desc.seed;
    p.rootKey = desc.rootKey;
    p.macros = desc.macros;
    p.stereo = desc.channels == 2;
    auto issue = [&](const std::string& node, const std::string& text) {
        if (issues) issues->push_back({node, text});
    };
    const size_t n = desc.nodes.size();
    auto indexOf = [&](const std::string& id) {
        for (size_t i = 0; i < n; ++i)
            if (desc.nodes[i].id == id) return static_cast<int>(i);
        return -1;
    };
    // the output, and what reaches it: the rest costs nothing (but is checked)
    int output = -1;
    for (size_t i = 0; i < n; ++i) {
        if (desc.nodes[i].type != "output") continue;
        if (output >= 0) issue(desc.nodes[i].id, "a second output: it is left out");
        else output = static_cast<int>(i);
    }
    if (output < 0) issue("", "there is no output node");
    struct Wire {
        bool parameter = false;
        int at = 0;
        int from = 0;
        float gain = 1.0f;
        bool late = false;  // into a node that breaks loops: its order does not matter
    };
    std::vector<std::vector<Wire>> wires(n);
    for (size_t i = 0; i < n; ++i) {
        const SoundNode& node = desc.nodes[i];
        const SoundNodeInfo* info = findSoundNode(node.type);
        if (!info) {
            issue(node.id, "there is no node type '" + node.type + "'");
            continue;
        }
        const std::vector<ParamInfo> params = node.paramInfos();
        for (const auto& [input, links] : node.inputs) {
            Wire w;
            bool known = false;
            for (int k = 0; k < info->inputCount && !known; ++k)
                if (input == info->inputs[k].id) w.at = k, known = true;
            for (size_t k = 0; k < params.size() && !known; ++k)
                if (input == params[k].id) {
                    if (!params[k].modulatable) issue(node.id, "'" + input + "' cannot be wired: set it in params");
                    else w.at = static_cast<int>(k), w.parameter = known = true;
                }
            if (!known) {
                if (std::none_of(params.begin(), params.end(), [&, name = input](const ParamInfo& q) { return name == q.id; })) issue(node.id, "it has no input '" + input + "'");
                continue;
            }
            w.late = (info->flags & kNodeBreaksLoop) && !w.parameter;
            for (const SoundLink& l : links) {
                w.from = indexOf(l.from);
                w.gain = l.gain;
                if (w.from < 0 || !findSoundNode(desc.nodes[static_cast<size_t>(w.from)].type)) issue(node.id, "'" + input + "' is wired to '" + l.from + "', which is not there");
                else if (desc.nodes[static_cast<size_t>(w.from)].type == "output") issue(node.id, "an output gives nothing to other nodes");
                else wires[i].push_back(w);
            }
        }
        for (const auto& [name, value] : node.params)
            if (std::none_of(params.begin(), params.end(), [&, key = name](const ParamInfo& q) { return key == q.id; })) issue(node.id, "it has no parameter '" + name + "'");
        if ((info->flags & kNodeMacro) && std::none_of(desc.macros.begin(), desc.macros.end(), [&](const SoundMacro& m) { return m.name == node.text; }))
            issue(node.id, "there is no macro '" + node.text + "'");
        if ((info->flags & kNodePoints) && node.curve.empty()) issue(node.id, "it has no points");
    }
    std::vector<char> needed(n, 0);
    if (output >= 0) {
        std::vector<int> open{output};
        needed[static_cast<size_t>(output)] = 1;
        while (!open.empty()) {
            const int at = open.back();
            open.pop_back();
            for (const Wire& w : wires[static_cast<size_t>(at)])
                if (!needed[static_cast<size_t>(w.from)]) needed[static_cast<size_t>(w.from)] = 1, open.push_back(w.from);
        }
        if (wires[static_cast<size_t>(output)].empty()) issue(desc.nodes[static_cast<size_t>(output)].id, "nothing is wired into the output");
    }
    // the order: a node after everything it takes
    p.index.assign(n, -1);
    std::vector<int> order;
    size_t left = static_cast<size_t>(std::count(needed.begin(), needed.end(), 1));
    std::vector<char> done(n, 0);
    while (left > 0) {
        int next = -1;
        for (size_t i = 0; i < n && next < 0; ++i)
            if (needed[i] && !done[i] && std::all_of(wires[i].begin(), wires[i].end(), [&](const Wire& w) { return w.late || done[static_cast<size_t>(w.from)]; })) next = static_cast<int>(i);
        if (next < 0) {  // a loop without a delay: it is cut where it is met first
            for (size_t i = 0; i < n && next < 0; ++i)
                if (needed[i] && !done[i]) next = static_cast<int>(i);
            issue(desc.nodes[static_cast<size_t>(next)].id, "it is part of a loop without a delay node: the loop is cut here");
            std::erase_if(wires[static_cast<size_t>(next)], [&](const Wire& w) { return !w.late && !done[static_cast<size_t>(w.from)]; });
        }
        done[static_cast<size_t>(next)] = 1;
        p.index[static_cast<size_t>(next)] = static_cast<int>(order.size());
        order.push_back(next);
        --left;
    }
    // which nodes carry two channels: a loop needs more than one look
    std::vector<char> stereo(n, 0);
    if (p.stereo)
        for (bool changed = true; changed;) {
            changed = false;
            for (int i : order) {
                const SoundNodeInfo* info = findSoundNode(desc.nodes[static_cast<size_t>(i)].type);
                bool two = (info->flags & kNodeStereo) != 0;
                for (const Wire& w : wires[static_cast<size_t>(i)]) two = two || (!w.parameter && stereo[static_cast<size_t>(w.from)]);
                if (info->flags & kNodeMono) two = false;
                if (info->flags & kNodeEffect)
                    if (const PluginFactory* f = findPlugin(desc.nodes[static_cast<size_t>(i)].text); f && (f->info->flags & kPluginStereoOnly)) two = true;
                if (two && !stereo[static_cast<size_t>(i)]) stereo[static_cast<size_t>(i)] = 1, changed = true;
            }
        }
    for (int i : order) {
        const SoundNode& node = desc.nodes[static_cast<size_t>(i)];
        const SoundNodeInfo* info = findSoundNode(node.type);
        Impl::Node& out = p.nodes.emplace_back();
        out.desc = node;
        out.inputs.resize(static_cast<size_t>(info->inputCount));
        const std::vector<ParamInfo> params = node.paramInfos();
        for (const ParamInfo& q : params) {
            Impl::Input& in = out.params.emplace_back();
            in.value = node.param(q.id, q.defaultValue);
            if (!std::isfinite(in.value)) in.value = q.defaultValue;
            if (q.type != ParamType::Float) in.value = std::clamp(in.value, q.min, q.max);  // (numbers may leave the slider's range)
        }
        for (const Wire& w : wires[static_cast<size_t>(i)]) (w.parameter ? out.params : out.inputs)[static_cast<size_t>(w.at)].links.push_back({p.index[static_cast<size_t>(w.from)], w.gain});
        out.feeds = (info->flags & kNodeBreaksLoop) != 0;
        out.setup.rate = static_cast<float>(p.rate);
        out.setup.stereo = stereo[static_cast<size_t>(i)] != 0;
        out.setup.id = static_cast<uint32_t>(fnv1a64(node.id));
        for (size_t m = 0; m < desc.macros.size(); ++m)
            if (desc.macros[m].name == node.text) out.setup.macro = static_cast<int>(m);
        if (info->flags & kNodeSound) {
            if (node.sound && loader) out.setup.sound = loader(node.sound, p.rate);
            if (!out.setup.sound) issue(node.id, node.sound ? "its sound cannot be read" : "no sound is chosen");
        }
        // (made once here to find what it cannot do; every voice makes its own)
        std::string error;
        SoundKernelSetup probe = out.setup;
        probe.error = &error;
        makeSoundKernel(node, probe);
        if (!error.empty()) issue(node.id, error);
    }
    if (output >= 0) p.output = p.index[static_cast<size_t>(output)];
    return program;
}

struct SoundGraphVoice::Impl {
    struct Input {
        std::vector<float> l, r;  // the sum of several links, or the value of a parameter
        bool stereo = false;
        bool own = false;         // it has buffers of its own
        int direct = -1;          // it is one node's output as it is
    };
    struct Node {
        std::unique_ptr<SoundKernel> kernel;
        std::vector<Input> inputs, params;
        std::vector<SoundSignal> signals;
        std::vector<const float*> values;
        std::vector<float> l, r;
        float peak = 0.0f;
    };
    std::shared_ptr<const SoundGraphProgram> program;
    std::vector<Node> nodes;
    std::vector<float> gate = std::vector<float>(kSoundBlock, 0.0f);
    std::vector<float> macros;
    SoundNote note;
    uint64_t at = 0;
    bool held = false;
    uint32_t used = kSoundBlock;  // samples of the current block that were given out

    void block() {
        const SoundGraphProgram::Impl& p = program->impl();
        std::fill(gate.begin(), gate.end(), held ? 1.0f : 0.0f);
        SoundBlock b;
        b.frames = kSoundBlock;
        b.rate = static_cast<float>(p.rate);
        b.at = at;
        b.gate = gate.data();
        b.note = &note;
        for (size_t i = 0; i < nodes.size(); ++i) run(p, b, i, false);
        for (size_t i = 0; i < nodes.size(); ++i)
            if (p.nodes[i].feeds) run(p, b, i, true);
        at += kSoundBlock;
        used = 0;
    }

    void run(const SoundGraphProgram::Impl& p, SoundBlock& b, size_t i, bool feed) {
        const SoundGraphProgram::Impl::Node& d = p.nodes[i];
        Node& n = nodes[i];
        auto sum = [&](const SoundGraphProgram::Impl::Input& from, Input& to) {
            if (from.links.empty() || to.direct >= 0) return;
            std::fill(to.l.begin(), to.l.end(), 0.0f);
            if (to.stereo) std::fill(to.r.begin(), to.r.end(), 0.0f);
            for (const auto& l : from.links) {
                const Node& s = nodes[static_cast<size_t>(l.from)];
                for (uint32_t k = 0; k < kSoundBlock; ++k) to.l[k] += s.l[k] * l.gain;
                if (to.stereo) {
                    const std::vector<float>& right = s.r.empty() ? s.l : s.r;
                    for (uint32_t k = 0; k < kSoundBlock; ++k) to.r[k] += right[k] * l.gain;
                }
            }
        };
        if (!feed || d.feeds)
            for (size_t k = 0; k < n.inputs.size(); ++k)
                if (!d.feeds || feed) sum(d.inputs[k], n.inputs[k]);
        if (!feed)
            for (size_t k = 0; k < n.params.size(); ++k) sum(d.params[k], n.params[k]);
        b.in = n.signals.data();
        b.params = n.values.data();
        b.l = n.l.data();
        b.r = n.r.empty() ? nullptr : n.r.data();
        if (feed) {
            n.kernel->feed(b);
            return;
        }
        n.kernel->process(b);
        // (a filter that blew up or a formula without an end must not reach the output)
        float worst = 0.0f;
        for (uint32_t k = 0; k < kSoundBlock; ++k) {
            if (!(std::fabs(n.l[k]) < 1e6f)) n.l[k] = 0.0f;
            worst = std::max(worst, std::fabs(n.l[k]));
        }
        for (float& v : n.r)
            if (!(std::fabs(v) < 1e6f)) v = 0.0f;
        n.peak = std::max(n.peak, worst);
    }
};

SoundGraphVoice::SoundGraphVoice(std::shared_ptr<const SoundGraphProgram> program) : impl_(std::make_unique<Impl>()) {
    Impl& m = *impl_;
    m.program = std::move(program);
    const SoundGraphProgram::Impl& p = m.program->impl();
    for (const SoundMacro& k : p.macros) m.macros.push_back(k.value);
    m.nodes.resize(p.nodes.size());
    for (size_t i = 0; i < p.nodes.size(); ++i) {
        Impl::Node& n = m.nodes[i];
        n.kernel = makeSoundKernel(p.nodes[i].desc, p.nodes[i].setup);
        n.l.assign(kSoundBlock, 0.0f);
        if (p.nodes[i].setup.stereo) n.r.assign(kSoundBlock, 0.0f);
    }
    for (size_t i = 0; i < p.nodes.size(); ++i) {
        Impl::Node& n = m.nodes[i];
        auto inputs = [&](const std::vector<SoundGraphProgram::Impl::Input>& from, std::vector<Impl::Input>& to, bool parameter) {
            to.resize(from.size());
            for (size_t k = 0; k < from.size(); ++k) {
                Impl::Input& in = to[k];
                const auto& links = from[k].links;
                for (const auto& l : links) in.stereo = in.stereo || (!parameter && !m.nodes[static_cast<size_t>(l.from)].r.empty());
                if (links.size() == 1 && links[0].gain == 1.0f) {
                    in.direct = links[0].from;
                } else if (!links.empty() || parameter) {
                    in.own = true;
                    in.l.assign(kSoundBlock, from[k].value);
                    if (in.stereo) in.r.assign(kSoundBlock, 0.0f);
                }
            }
        };
        inputs(p.nodes[i].inputs, n.inputs, false);
        inputs(p.nodes[i].params, n.params, true);
    }
    for (Impl::Node& n : m.nodes) {
        for (const Impl::Input& in : n.inputs) {
            SoundSignal s;
            if (in.direct >= 0) {
                const Impl::Node& from = m.nodes[static_cast<size_t>(in.direct)];
                s = {from.l.data(), from.r.empty() ? from.l.data() : from.r.data()};
            } else if (in.own) {
                s = {in.l.data(), in.stereo ? in.r.data() : in.l.data()};
            }
            n.signals.push_back(s);
        }
        n.signals.resize(std::max<size_t>(4, n.signals.size()));  // (the math nodes look at four)
        for (const Impl::Input& in : n.params) n.values.push_back(in.direct >= 0 ? m.nodes[static_cast<size_t>(in.direct)].l.data() : in.l.data());
    }
}

SoundGraphVoice::~SoundGraphVoice() = default;

void SoundGraphVoice::start(int key, float velocity, uint32_t variation) {
    Impl& m = *impl_;
    const SoundGraphProgram::Impl& p = m.program->impl();
    m.note.key = key;
    m.note.hz = keyToHz(static_cast<float>(key));
    m.note.ratio = std::exp2(static_cast<float>(key - p.rootKey) / 12.0f);
    m.note.velocity = velocity;
    m.note.seed = p.seed + variation * 7919u;
    m.note.macros = m.macros.empty() ? nullptr : m.macros.data();
    m.at = 0;
    m.held = true;
    m.used = kSoundBlock;
    for (Impl::Node& n : m.nodes) {
        std::fill(n.l.begin(), n.l.end(), 0.0f);
        std::fill(n.r.begin(), n.r.end(), 0.0f);
        n.kernel->reset(m.note);
    }
}

void SoundGraphVoice::release() { impl_->held = false; }

void SoundGraphVoice::setMacro(int index, float value) {
    if (index >= 0 && index < static_cast<int>(impl_->macros.size())) impl_->macros[static_cast<size_t>(index)] = value;
}

void SoundGraphVoice::process(float* left, float* right, uint32_t frames, float gain) {
    Impl& m = *impl_;
    const int output = m.program->impl().output;
    if (output < 0) return;
    const Impl::Node& out = m.nodes[static_cast<size_t>(output)];
    for (uint32_t i = 0; i < frames;) {
        if (m.used >= kSoundBlock) m.block();
        const uint32_t n = std::min(frames - i, kSoundBlock - m.used);
        const float* l = out.l.data() + m.used;
        const float* r = out.r.empty() ? l : out.r.data() + m.used;
        for (uint32_t k = 0; k < n; ++k) left[i + k] += l[k] * gain;
        if (right)
            for (uint32_t k = 0; k < n; ++k) right[i + k] += r[k] * gain;
        m.used += n;
        i += n;
    }
}

float SoundGraphVoice::takePeak(int node) {
    const auto& index = impl_->program->impl().index;
    if (node < 0 || node >= static_cast<int>(index.size()) || index[static_cast<size_t>(node)] < 0) return 0.0f;
    return std::exchange(impl_->nodes[static_cast<size_t>(index[static_cast<size_t>(node)])].peak, 0.0f);
}

namespace {

// Half the sample rate: a half-band low-pass (windowed sinc, 63 taps), then every second sample.
std::vector<float> halve(const std::vector<float>& x) {
    constexpr int kHalf = 31;
    static const std::vector<float> taps = [] {
        std::vector<float> t(kHalf * 2 + 1);
        float sum = 0.0f;
        for (int i = -kHalf; i <= kHalf; ++i) {
            const float a = 3.14159265f * static_cast<float>(i) * 0.48f;
            const float w = 0.42f + 0.5f * std::cos(3.14159265f * static_cast<float>(i) / (kHalf + 1)) + 0.08f * std::cos(6.2831853f * static_cast<float>(i) / (kHalf + 1));
            sum += t[static_cast<size_t>(i + kHalf)] = (i == 0 ? 1.0f : std::sin(a) / a) * w;
        }
        for (float& v : t) v /= sum;
        return t;
    }();
    std::vector<float> out(x.size() / 2);
    const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(x.size());
    for (size_t o = 0; o < out.size(); ++o) {
        const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(o) * 2;
        float v = 0.0f;
        for (std::ptrdiff_t k = std::max<std::ptrdiff_t>(0, at - kHalf); k <= std::min(n - 1, at + kHalf); ++k) v += x[static_cast<size_t>(k)] * taps[static_cast<size_t>(k - at + kHalf)];
        out[o] = v;
    }
    return out;
}

}  // namespace

std::shared_ptr<SoundData> renderSoundGraph(const SoundGraphDesc& desc, uint32_t sampleRate, const SoundLoader& loader, std::vector<SoundGraphIssue>* issues) {
    const uint32_t rate = sampleRate ? sampleRate : 48000;
    const uint32_t over = static_cast<uint32_t>(std::max(1, desc.oversample));
    const uint32_t inner = rate * over;
    const auto program = SoundGraphProgram::build(desc, inner, loader, issues);
    if (program->impl().output < 0) return nullptr;
    SoundGraphVoice voice(program);
    voice.start(desc.rootKey, 1.0f);
    const bool automatic = desc.length <= 0.0f;
    const double seconds = automatic ? kLongest : desc.length;
    const uint64_t body = std::max<uint64_t>(1, static_cast<uint64_t>(std::llround(seconds * rate)));
    const uint64_t blend = desc.loop && !automatic ? std::min<uint64_t>(body, static_cast<uint64_t>(std::llround(desc.loopFade * static_cast<float>(rate)))) : 0;
    const uint64_t total = (body + blend) * over;
    std::vector<float> ch[2];
    ch[0].reserve(automatic ? 0 : total);
    const uint64_t release = desc.hold > 0.0f ? static_cast<uint64_t>(static_cast<double>(desc.hold) * inner) : UINT64_MAX;
    float peak = 0.0f, recent = 0.0f;
    uint64_t quiet = 0;
    constexpr uint32_t kStep = 1024;
    for (uint64_t at = 0; at < total;) {
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(kStep, total - at));
        if (at >= release) voice.release();
        for (int c = 0; c < desc.channels; ++c) ch[c].resize(at + n, 0.0f);
        voice.process(ch[0].data() + at, desc.channels == 2 ? ch[1].data() + at : nullptr, n);
        if (automatic) {
            recent = 0.0f;
            for (int c = 0; c < desc.channels; ++c)
                for (uint32_t i = 0; i < n; ++i) recent = std::max(recent, std::fabs(ch[c][at + i]));
            peak = std::max(peak, recent);
            quiet = recent < peak * 0.0003f ? quiet + n : 0;
            if (peak > 0.0f && quiet > inner / 4) {
                for (int c = 0; c < desc.channels; ++c) ch[c].resize(at + n - quiet + inner / 50);
                break;
            }
        }
        at += n;
    }
    for (uint32_t o = over; o > 1; o /= 2)
        for (int c = 0; c < desc.channels; ++c) ch[c] = halve(ch[c]);
    auto out = std::make_shared<SoundData>();
    out->channels = static_cast<uint32_t>(desc.channels);
    out->sampleRate = rate;
    if (blend > 0)  // the end goes on under the start, so that the last sample runs into the first
        for (int c = 0; c < desc.channels; ++c) {
            for (uint64_t i = 0; i < blend && body + i < ch[c].size(); ++i) {
                const float k = (static_cast<float>(i) + 0.5f) / static_cast<float>(blend) * 1.57079633f;
                ch[c][i] = ch[c][i] * std::sin(k) + ch[c][body + i] * std::cos(k);
            }
            ch[c].resize(body);
        }
    out->frames = ch[0].size();
    if (!desc.loop && desc.fadeOut > 0.0f) {
        const uint64_t fade = std::min<uint64_t>(out->frames, static_cast<uint64_t>(desc.fadeOut * static_cast<float>(rate)));
        for (int c = 0; c < desc.channels; ++c)
            for (uint64_t i = 0; i < fade; ++i) ch[c][out->frames - 1 - i] *= static_cast<float>(i) / static_cast<float>(fade);
    }
    float gain = 1.0f;
    if (desc.normalize) {
        float loudest = 0.0f;
        for (int c = 0; c < desc.channels; ++c)
            for (float v : ch[c]) loudest = std::max(loudest, std::fabs(v));
        if (loudest > 1e-9f) gain = dbToGain(desc.peakDb) / loudest;
    }
    out->samples.resize(out->frames * out->channels);
    for (uint64_t i = 0; i < out->frames; ++i)
        for (uint32_t c = 0; c < out->channels; ++c) out->samples[i * out->channels + c] = ch[c][i] * gain;
    return out;
}

// ------------------------------------------------------------------------------------ sounds of graphs

namespace {

struct SharedPaths {
    std::mutex mutex;
    std::map<AssetId, fs::path> files;
    const AssetDatabase* from = nullptr;
    uint64_t revision = 0;
};
SharedPaths& sharedPaths() {
    static SharedPaths s;
    return s;
}
thread_local int g_graphDepth = 0;  // a graph that plays a graph that plays the first one ends somewhere

}  // namespace

void shareSoundPaths(const AssetDatabase& assets) {
    SharedPaths& s = sharedPaths();
    std::lock_guard lock(s.mutex);
    if (s.from == &assets && s.revision == assets.revision()) return;
    s.from = &assets;
    s.revision = assets.revision();
    s.files.clear();
    for (const AssetInfo* a : assets.list(AssetType::Audio)) s.files[a->id] = a->path;
}

void shareSoundPath(AssetId sound, const fs::path& file) {
    SharedPaths& s = sharedPaths();
    std::lock_guard lock(s.mutex);
    s.files[sound] = file;
    s.from = nullptr;
}

SoundLoader sharedSoundLoader() {
    return [](AssetId sound, uint32_t rate) -> std::shared_ptr<const SoundData> {
        if (g_graphDepth >= 4) return nullptr;
        fs::path file;
        {
            SharedPaths& s = sharedPaths();
            std::lock_guard lock(s.mutex);
            const auto it = s.files.find(sound);
            if (it == s.files.end()) return nullptr;
            file = it->second;
        }
        ++g_graphDepth;
        auto data = decodeSoundFile(file, rate);
        --g_graphDepth;
        return data;
    };
}

}  // namespace me::audio

#include "me/animation/AnimatorController.h"
#include "me/animation/AnimationClip.h"

#include <algorithm>
#include <functional>
#include <iterator>

#include <nlohmann/json.hpp>

#include "me/animation/AnimMath.h"
#include "me/animation/AnimationComponents.h"
#include "me/animation/Retarget.h"
#include "me/animation/Skeleton.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"

namespace me::anim {

namespace {
const char* const kOps[] = {">", "<", "==", "!=", "true", "false", "trigger"};
const char* const kTypes[] = {"float", "bool", "trigger"};
const char* const* const kPresets = kAnimationMaskPresets;  // AnimationComponents.h: shared with action clips

template <class E, size_t N>
E enumFrom(const std::string& s, const char* const (&names)[N], E fallback) {
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return static_cast<E>(i);
    return fallback;
}
}  // namespace

const char* conditionOpName(ConditionOp op) { return kOps[static_cast<size_t>(op)]; }
const char* const* boneMaskPresets(size_t& count) {
    count = kAnimationMaskPresetCount;
    return kPresets;
}

BoneMask clipRegionMask(const AnimationClip& clip) {
    BoneMask m;
    m.preset = clip.regionPreset;
    m.bones = clip.regionBones;
    m.exclude = clip.regionExclude;
    return m;
}

std::vector<float> resolveMask(const BoneMask& mask, const Skeleton& s) {
    const size_t n = s.bones.size();
    if (mask.empty()) return std::vector<float>(n, 1.0f);
    std::vector<float> w(n, 0.0f);
    // a bone and every bone below it (parents come before their children)
    auto branch = [&](int top, float value) {
        if (top < 0) return;
        std::vector<char> in(n, 0);
        in[static_cast<size_t>(top)] = 1;
        w[static_cast<size_t>(top)] = value;
        for (size_t b = static_cast<size_t>(top) + 1; b < n; ++b) {
            const int p = s.bones[b].parent;
            if (p >= 0 && in[static_cast<size_t>(p)]) in[b] = 1, w[b] = value;
        }
    };
    if (!mask.preset.empty()) {
        const Humanoid h = humanoidOf(s);
        auto bone = [&](HumanBone b) { return h[b].empty() ? -1 : s.find(h[b]); };
        auto first = [&](std::initializer_list<HumanBone> bones) {
            for (HumanBone b : bones)
                if (const int i = bone(b); i >= 0) return i;
            return -1;
        };
        const std::string& p = mask.preset;
        if (p == "upperBody") branch(first({HumanBone::Spine, HumanBone::Chest}), 1.0f);
        if (p == "lowerBody") {
            if (const int hips = bone(HumanBone::Hips); hips >= 0) w[static_cast<size_t>(hips)] = 1.0f;
            branch(bone(HumanBone::LeftUpperLeg), 1.0f);
            branch(bone(HumanBone::RightUpperLeg), 1.0f);
        }
        if (p == "legs") branch(bone(HumanBone::LeftUpperLeg), 1.0f), branch(bone(HumanBone::RightUpperLeg), 1.0f);
        if (p == "head") branch(first({HumanBone::Neck, HumanBone::Head}), 1.0f);
        if (p == "arms" || p == "leftArm") branch(first({HumanBone::LeftShoulder, HumanBone::LeftUpperArm}), 1.0f);
        if (p == "arms" || p == "rightArm") branch(first({HumanBone::RightShoulder, HumanBone::RightUpperArm}), 1.0f);
    }
    for (const std::string& name : mask.bones) branch(s.find(name), 1.0f);
    for (const std::string& name : mask.exclude) branch(s.find(name), 0.0f);
    return w;
}

int AnimatorController::layerCount() const { return 1 + static_cast<int>(layers.size()); }

const AnimatorController& AnimatorController::layerMachine(int layer) const {
    return layer <= 0 || static_cast<size_t>(layer) > layers.size() ? *this : layers[static_cast<size_t>(layer) - 1].machine;
}

int AnimatorController::findLayer(std::string_view name) const {
    if (name == "Base") return 0;
    for (size_t i = 0; i < layers.size(); ++i)
        if (layers[i].name == name) return static_cast<int>(i) + 1;
    return -1;
}

void AnimatorController::shareParameters() {
    for (AnimatorLayer& l : layers) {
        l.machine.parameters = parameters;
        l.weightHash = l.weightParameter.empty() ? 0 : nameHash(l.weightParameter);
    }
}

float layerWeight(const AnimatorController& c, int layer, float set, const AnimationParameters* params) {
    if (layer <= 0 || static_cast<size_t>(layer) > c.layers.size()) return 1.0f;
    const AnimatorLayer& l = c.layers[static_cast<size_t>(layer) - 1];
    float w = set >= 0.0f ? set : l.weight;
    if (l.weightHash) {
        const AnimatorParameter* p = c.findParameter(l.weightHash);
        const float fallback = p ? p->defaultValue : 1.0f;
        w *= params ? params->get(l.weightHash, fallback) : fallback;
    }
    return std::clamp(w, 0.0f, 1.0f);
}
const char* parameterTypeName(ParameterType type) { return kTypes[static_cast<size_t>(type)]; }

int AnimatorController::findState(std::string_view name) const { return findStateHash(nameHash(name)); }

int AnimatorController::findStateHash(uint32_t hash) const {
    for (size_t i = 0; i < states.size(); ++i)
        if (states[i].hash == hash) return static_cast<int>(i);
    return -1;
}

const AnimatorParameter* AnimatorController::findParameter(uint32_t hash) const {
    for (const AnimatorParameter& p : parameters)
        if (p.hash == hash) return &p;
    return nullptr;
}

namespace {
// The states, transitions and default state of one machine (a controller's base layer or a layer).
nlohmann::json machineJson(const AnimatorController& machine) {
    using json = nlohmann::json;
    const auto& states = machine.states;
    const auto& transitions = machine.transitions;
    const int defaultState = machine.defaultState;
    json statesJson = json::array();
    for (const AnimatorStateDef& s : states) {
        json events = json::array();
        for (const AnimatorEventDef& e : s.events) events.push_back({{"name", e.name}, {"time", e.time}, {"server", e.server}});
        json sj{{"name", s.name}, {"motion", AssetDatabase::idToString(s.motion)}, {"speed", s.speed}, {"loop", s.loop}, {"position", {s.x, s.y}}};
        if (!s.clip.empty()) sj["clip"] = s.clip;
        if (!events.empty()) sj["events"] = events;
        statesJson.push_back(std::move(sj));
    }
    auto stateName = [&](int i) { return i >= 0 && static_cast<size_t>(i) < states.size() ? states[static_cast<size_t>(i)].name : std::string("Any"); };
    json transitionsJson = json::array();
    for (const AnimatorTransition& t : transitions) {
        json conditions = json::array();
        for (const AnimatorCondition& c : t.conditions) {
            json cj{{"parameter", c.parameter}, {"op", conditionOpName(c.op)}};
            if (c.op <= ConditionOp::NotEqual) cj["value"] = c.value;
            conditions.push_back(std::move(cj));
        }
        json tj{{"from", t.from < 0 ? std::string("Any") : stateName(t.from)},
                {"to", stateName(t.to)},
                {"conditions", conditions},
                {"exitTime", t.exitTime},
                {"duration", t.duration}};
        if (t.crossFade) tj["blend"] = "crossfade";
        transitionsJson.push_back(std::move(tj));
    }
    return json{{"defaultState", states.empty() ? std::string() : stateName(defaultState)}, {"states", statesJson}, {"transitions", transitionsJson}};
}
}  // namespace

nlohmann::json AnimatorController::toJson() const {
    using json = nlohmann::json;
    json params = json::array();
    for (const AnimatorParameter& p : parameters) params.push_back({{"name", p.name}, {"type", parameterTypeName(p.type)}, {"default", p.defaultValue}});
    json out = machineJson(*this);
    out["version"] = 1;
    out["parameters"] = params;
    if (!layers.empty()) {
        json layersJson = json::array();
        for (const AnimatorLayer& l : layers) {
            json lj = machineJson(l.machine);
            lj["name"] = l.name;
            lj["blend"] = l.blend == LayerBlend::Additive ? "additive" : "override";
            lj["weight"] = l.weight;
            if (!l.weightParameter.empty()) lj["weightParameter"] = l.weightParameter;
            if (!l.mask.empty()) {
                json mask = json::object();
                if (!l.mask.preset.empty()) mask["preset"] = l.mask.preset;
                if (!l.mask.bones.empty()) mask["bones"] = l.mask.bones;
                if (!l.mask.exclude.empty()) mask["exclude"] = l.mask.exclude;
                lj["mask"] = std::move(mask);
            }
            layersJson.push_back(std::move(lj));
        }
        out["layers"] = std::move(layersJson);
    }
    return out;
}

namespace {
// States, transitions and the default state of one machine; `out.parameters` are already there (warnings).
void parseMachine(const nlohmann::json& j, AnimatorController& out, const std::function<void(std::string)>& warn) {
    using json = nlohmann::json;
    for (const json& sj : j.value("states", json::array())) {
        if (!sj.is_object()) continue;
        AnimatorStateDef s;
        s.name = sj.value("name", std::string());
        if (s.name.empty()) s.name = "State " + std::to_string(out.states.size() + 1);
        s.hash = nameHash(s.name);
        s.motion = AssetDatabase::idFromString(sj.value("motion", std::string()));
        s.clip = sj.value("clip", std::string());
        s.speed = sj.value("speed", 1.0f);
        s.loop = sj.value("loop", true);
        const json pos = sj.value("position", json::array());
        if (pos.is_array() && pos.size() == 2 && pos[0].is_number() && pos[1].is_number()) s.x = pos[0].get<float>(), s.y = pos[1].get<float>();
        for (const json& ej : sj.value("events", json::array()))
            if (ej.is_object()) s.events.push_back({ej.value("name", std::string()), ej.value("time", 0.0f), ej.value("server", true)});
        if (out.findStateHash(s.hash) >= 0) warn("two states are called '" + s.name + "'");
        out.states.push_back(std::move(s));
    }
    out.defaultState = std::max(0, out.findState(j.value("defaultState", std::string())));
    for (const json& tj : j.value("transitions", json::array())) {
        if (!tj.is_object()) continue;
        AnimatorTransition t;
        const std::string from = tj.value("from", std::string("Any")), to = tj.value("to", std::string());
        t.from = from == "Any" ? -1 : out.findState(from);
        t.to = out.findState(to);
        if ((from != "Any" && t.from < 0) || t.to < 0) {
            warn("transition " + from + " -> " + to + ": no such state");
            continue;
        }
        for (const json& cj : tj.value("conditions", json::array())) {
            if (!cj.is_object()) continue;
            AnimatorCondition c;
            c.parameter = cj.value("parameter", std::string());
            c.hash = nameHash(c.parameter);
            c.op = enumFrom(cj.value("op", std::string(">")), kOps, ConditionOp::Greater);
            c.value = cj.value("value", 0.0f);
            if (!out.findParameter(c.hash)) warn("transition " + from + " -> " + to + ": no parameter '" + c.parameter + "'");
            t.conditions.push_back(std::move(c));
        }
        t.exitTime = tj.value("exitTime", -1.0f);
        t.duration = std::max(0.0f, tj.value("duration", 0.2f));
        t.crossFade = tj.value("blend", std::string("inertial")) == "crossfade";
        if (t.conditions.empty() && t.exitTime < 0.0f) {
            warn("transition " + from + " -> " + to + " has neither conditions nor an exit time: it uses exit time 1");
            t.exitTime = 1.0f;
        }
        out.transitions.push_back(std::move(t));
    }
}
}  // namespace

bool AnimatorController::fromJson(const nlohmann::json& j, AnimatorController& out, std::string* error, std::vector<std::string>* warnings) {
    using json = nlohmann::json;
    if (!j.is_object()) {
        if (error) *error = "not an animator controller";
        return false;
    }
    out = AnimatorController{};
    auto warn = [&](std::string w) {
        if (warnings) warnings->push_back(std::move(w));
    };
    for (const json& pj : j.value("parameters", json::array())) {
        if (!pj.is_object()) continue;
        AnimatorParameter p;
        p.name = pj.value("name", std::string());
        if (p.name.empty()) continue;
        p.hash = nameHash(p.name);
        p.type = enumFrom(pj.value("type", std::string("float")), kTypes, ParameterType::Float);
        p.defaultValue = pj.value("default", 0.0f);
        out.parameters.push_back(std::move(p));
    }
    parseMachine(j, out, warn);
    for (const json& lj : j.value("layers", json::array())) {
        if (!lj.is_object()) continue;
        if (static_cast<int>(out.layers.size()) + 1 >= kMaxLayers) {
            warn("more than " + std::to_string(kMaxLayers - 1) + " layers: the others are left out");
            break;
        }
        AnimatorLayer l;
        l.name = lj.value("name", std::string("Layer ") + std::to_string(out.layers.size() + 1));
        l.blend = lj.value("blend", std::string("override")) == "additive" ? LayerBlend::Additive : LayerBlend::Override;
        l.weight = std::clamp(lj.value("weight", 1.0f), 0.0f, 1.0f);
        l.weightParameter = lj.value("weightParameter", std::string());
        if (!l.weightParameter.empty() && !out.findParameter(nameHash(l.weightParameter)))
            warn("layer " + l.name + ": no parameter '" + l.weightParameter + "' for its weight");
        const json mask = lj.value("mask", json::object());
        if (mask.is_object()) {
            l.mask.preset = mask.value("preset", std::string());
            l.mask.bones = mask.value("bones", std::vector<std::string>());
            l.mask.exclude = mask.value("exclude", std::vector<std::string>());
            if (!l.mask.preset.empty() && animationMaskIndex(l.mask.preset.c_str()) == 0)
                warn("layer " + l.name + ": no mask preset '" + l.mask.preset + "'");
        }
        l.machine.parameters = out.parameters;
        parseMachine(lj, l.machine, [&](std::string w) { warn("layer " + l.name + ": " + w); });
        out.layers.push_back(std::move(l));
    }
    out.shareParameters();
    return true;
}

bool readAnimatorController(const std::filesystem::path& path, AnimatorController& out, std::string* error) {
    nlohmann::json j;
    if (!scene::readJson(path, j, error)) return false;
    try {
        return AnimatorController::fromJson(j, out, error);
    } catch (const std::exception& e) {
        if (error) *error = path.string() + ": " + e.what();
        return false;
    }
}

bool writeAnimatorController(const std::filesystem::path& path, const AnimatorController& controller, std::string* error) {
    return scene::writeJson(path, controller.toJson(), error);
}

}  // namespace me::anim

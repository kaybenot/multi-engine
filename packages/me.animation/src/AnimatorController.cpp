#include "me/animation/AnimatorController.h"

#include <algorithm>

#include <nlohmann/json.hpp>

#include "me/animation/AnimMath.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"

namespace me::anim {

namespace {
const char* const kOps[] = {">", "<", "==", "!=", "true", "false", "trigger"};
const char* const kTypes[] = {"float", "bool", "trigger"};

template <class E, size_t N>
E enumFrom(const std::string& s, const char* const (&names)[N], E fallback) {
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return static_cast<E>(i);
    return fallback;
}
}  // namespace

const char* conditionOpName(ConditionOp op) { return kOps[static_cast<size_t>(op)]; }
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

nlohmann::json AnimatorController::toJson() const {
    using json = nlohmann::json;
    json params = json::array();
    for (const AnimatorParameter& p : parameters) params.push_back({{"name", p.name}, {"type", parameterTypeName(p.type)}, {"default", p.defaultValue}});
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
        transitionsJson.push_back({{"from", t.from < 0 ? std::string("Any") : stateName(t.from)},
                                   {"to", stateName(t.to)},
                                   {"conditions", conditions},
                                   {"exitTime", t.exitTime},
                                   {"duration", t.duration}});
    }
    return json{{"version", 1},
                {"parameters", params},
                {"defaultState", states.empty() ? std::string() : stateName(defaultState)},
                {"states", statesJson},
                {"transitions", transitionsJson}};
}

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
        if (t.conditions.empty() && t.exitTime < 0.0f) {
            warn("transition " + from + " -> " + to + " has neither conditions nor an exit time: it uses exit time 1");
            t.exitTime = 1.0f;
        }
        out.transitions.push_back(std::move(t));
    }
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

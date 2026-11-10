#pragma once
// Animator controllers (.animator, JSON under Assets/): a state machine of animations, like
// Unity's Animator Controller. States play a clip or a blend tree; transitions move between them
// when their conditions on parameters hold (Speed > 0.1, Jump triggered, Grounded true) and/or the
// state reached its exit time; events mark moments of a state ("Hit" at 40%).
//
// The machine itself (StateMachine.h) needs no poses: the server runs it to know which state an
// entity is in and when gameplay events happen, clients follow the server's state and pose.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me::anim {

enum class ParameterType : uint8_t { Float, Bool, Trigger };

struct AnimatorParameter {
    std::string name;
    uint32_t hash = 0;  // nameHash(name): the AnimationParameters slot it lives in
    ParameterType type = ParameterType::Float;
    float defaultValue = 0.0f;
};

enum class ConditionOp : uint8_t { Greater, Less, Equal, NotEqual, True, False, Triggered };

struct AnimatorCondition {
    std::string parameter;
    uint32_t hash = 0;
    ConditionOp op = ConditionOp::Greater;
    float value = 0.0f;
};

struct AnimatorEventDef {
    std::string name;
    float time = 0.0f;    // normalized time of the state (0..1)
    bool server = true;   // gameplay (the server's world) or cosmetic (each client's world)
};

struct AnimatorStateDef {
    std::string name;
    uint32_t hash = 0;
    uint64_t motion = 0;  // AssetId of a model (with `clip`) or of a .blendtree
    std::string clip;
    float speed = 1.0f;
    bool loop = true;
    std::vector<AnimatorEventDef> events;
    float x = 0.0f, y = 0.0f;  // where the editor draws it
};

struct AnimatorTransition {
    int from = -1;  // state index, -1 = from any state
    int to = 0;
    std::vector<AnimatorCondition> conditions;
    float exitTime = -1.0f;  // normalized time the state must have reached (< 0: none)
    float duration = 0.2f;   // seconds of cross-fade
};

struct AnimatorController {
    std::vector<AnimatorParameter> parameters;
    std::vector<AnimatorStateDef> states;
    std::vector<AnimatorTransition> transitions;
    int defaultState = 0;

    int findState(std::string_view name) const;
    int findStateHash(uint32_t hash) const;
    const AnimatorParameter* findParameter(uint32_t hash) const;

    nlohmann::json toJson() const;
    // Problems (unknown states / parameters in transitions) go to `warnings`; they do not fail.
    static bool fromJson(const nlohmann::json& j, AnimatorController& out, std::string* error = nullptr, std::vector<std::string>* warnings = nullptr);
};

bool readAnimatorController(const std::filesystem::path& path, AnimatorController& out, std::string* error = nullptr);
bool writeAnimatorController(const std::filesystem::path& path, const AnimatorController& controller, std::string* error = nullptr);

const char* conditionOpName(ConditionOp op);   // ">", "<", "==", "!=", "true", "false", "trigger"
const char* parameterTypeName(ParameterType type);  // "float", "bool", "trigger"

}  // namespace me::anim

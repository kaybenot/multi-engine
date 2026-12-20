#pragma once
// Animator controllers (.animator, JSON under Assets/): a state machine of animations.
// States play a clip or a blend tree; transitions move between them
// when their conditions on parameters hold (Speed > 0.1, Jump triggered, Grounded true) and/or the
// state reached its exit time; events mark moments of a state ("Hit" at 40%).
//
// The machine itself (StateMachine.h) needs no poses: the server runs it to know which state an
// entity is in and when gameplay events happen, clients follow the server's state and pose.
//
// Layers: the states above are the base layer (layer 0). Up to three more layers each run a state
// machine of their own on the same parameters, over the base: an override layer replaces the bones
// of its mask (an upper-body attack over walking), an additive layer adds its clips' change from
// their first frame (or additive clips) to them (breathing, leaning). A layer's weight is a number,
// optionally times a parameter, and Animation.SetLayerWeight can set it while the game runs.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me {
struct AnimationParameters;
}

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
    float duration = 0.2f;   // seconds of the transition
    bool crossFade = false;  // "blend": "crossfade" (both states evaluated); default "inertial" (Inertialization.h)
};

enum class LayerBlend : uint8_t { Override, Additive };

// The bones a layer changes. Empty: all of them. A preset names a part of a humanoid (bones found
// by name, Retarget.h); bones and exclude name bones, each with the bones below it.
struct BoneMask {
    std::string preset;  // "", "upperBody", "lowerBody", "head", "arms", "leftArm", "rightArm", "legs"
    std::vector<std::string> bones;
    std::vector<std::string> exclude;
    bool empty() const { return preset.empty() && bones.empty() && exclude.empty(); }
};
const char* const* boneMaskPresets(size_t& count);  // the preset names, for menus
struct Skeleton;
// Per bone of a skeleton: 1 when the mask takes it, 0 when not (an empty mask takes every bone). Presets find
// the humanoid's bones by name; a preset whose bones are not there takes nothing.
std::vector<float> resolveMask(const BoneMask& mask, const Skeleton& skeleton);
struct AnimationClip;
// A clip's region as a mask (AnimationClip::regionPreset / regionBones / regionExclude); empty region: every bone.
BoneMask clipRegionMask(const AnimationClip& clip);

struct AnimatorLayer;

struct AnimatorController {
    static constexpr int kMaxLayers = 4;  // the base layer and three more

    std::vector<AnimatorParameter> parameters;
    std::vector<AnimatorStateDef> states;
    std::vector<AnimatorTransition> transitions;
    int defaultState = 0;
    std::vector<AnimatorLayer> layers;  // layers 1.. (the base layer is this controller's states)

    int layerCount() const;
    // A layer's machine: 0 is this controller, n the n-th layer's (its parameters are a copy of these).
    const AnimatorController& layerMachine(int layer) const;
    int findLayer(std::string_view name) const;  // -1: none ("Base" is 0)
    // The parameters into every layer's machine (after the parameters changed; fromJson does it).
    void shareParameters();

    int findState(std::string_view name) const;
    int findStateHash(uint32_t hash) const;
    const AnimatorParameter* findParameter(uint32_t hash) const;

    nlohmann::json toJson() const;
    // Problems (unknown states / parameters in transitions) go to `warnings`; they do not fail.
    static bool fromJson(const nlohmann::json& j, AnimatorController& out, std::string* error = nullptr, std::vector<std::string>* warnings = nullptr);
};

struct AnimatorLayer {
    std::string name;
    LayerBlend blend = LayerBlend::Override;
    float weight = 1.0f;
    std::string weightParameter;  // optional: the weight is multiplied by this parameter
    uint32_t weightHash = 0;
    BoneMask mask;
    AnimatorController machine;  // states, transitions, default state (no layers of its own)
};

// A layer's weight now: Animation.SetLayerWeight's (`set` >= 0) or the controller's, times its weight
// parameter; 0..1. Layer 0 is always 1.
float layerWeight(const AnimatorController& controller, int layer, float set, const ::me::AnimationParameters* params);

bool readAnimatorController(const std::filesystem::path& path, AnimatorController& out, std::string* error = nullptr);
bool writeAnimatorController(const std::filesystem::path& path, const AnimatorController& controller, std::string* error = nullptr);

const char* conditionOpName(ConditionOp op);   // ">", "<", "==", "!=", "true", "false", "trigger"
const char* parameterTypeName(ParameterType type);  // "float", "bool", "trigger"

}  // namespace me::anim

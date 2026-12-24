#pragma once
// A rig (.rig, JSON in Assets/): how a skeleton is animated in Animation Studio. Joint limits per bone, IK
// chains, the controls the animator drags, selection sets and the picker layout
// (docs/design/animation-studio.md), and hit capsules that replace the automatic ones (docs/design/rig-hit-capsules.md). One rig serves every model with the same bone names. A model
// names its rig in its .meta ("rig": "<asset id>"); the model import bakes the rig's joint limits and hit
// capsules into the skeleton (.skel), which is all a running game needs of it (run-time IK keeps to the same limits).
// Templates make a starting rig from a skeleton: humanoid (from its humanoid profile), quadruped (four legs found by
// shape: runs of bones that reach down to the ground, front and hind by where they are; a spine to the head, a tail),
// chains, empty.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/animation/JointLimits.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

enum class RigSolver : uint8_t { TwoBone, Fabrik, Ccd };
const char* rigSolverName(RigSolver s);  // "twoBone", "fabrik", "ccd"

struct RigJoint {
    std::string bone;
    JointLimit limit;
};

// An IK chain: the animator drags its end, the bones from start to end follow (within their limits).
struct RigChain {
    std::string name, start, end;
    RigSolver solver = RigSolver::Fabrik;
    std::string pole = "auto";  // twoBone: "auto" (keeps the current bend) or a bone the middle joint bends towards
};

// What the animator grabs in the viewport: the end of a chain (an IK handle) or a bone (FK).
struct RigControl {
    std::string name;
    std::string chain;  // an IK handle of this chain, or
    std::string bone;   // a bone turned directly
    std::string shape = "sphere";  // "sphere", "cube", "circle", "foot", "box"
    uint32_t color = 0xf5c33f;     // 0xRRGGBB: left blue, right red, middle yellow by convention
    bool lookAt = false;           // the bone aims at the control (heads, eyes)
    std::string rollHeel, rollBall;  // foot roll pivots (bones); empty: no roll
};

// A hit capsule of a bone (HitCapsules.h), instead of the one made from the vertices it moves: a segment in the bone's
// space and a radius. A bone may have several. Radius 0: the bone has none.
struct RigHitCapsule {
    std::string bone;
    Vec3 a, b;
    float radius = 0.0f;
};

struct SelectionSet {
    std::string name;
    std::vector<std::string> bones;
};

enum class RigTemplate : uint8_t { Empty, Humanoid, Chains, Quadruped };
const char* rigTemplateName(RigTemplate t);  // "empty", "humanoid", "chains", "quadruped"
bool rigTemplateFrom(std::string_view name, RigTemplate& out);

struct Rig {
    uint64_t skeleton = 0;     // the model it was made for (the editor's default preview)
    std::string templateName;  // what it was made from ("humanoid", ...): informational
    std::vector<RigJoint> joints;
    std::vector<RigChain> chains;
    std::vector<RigControl> controls;
    std::vector<SelectionSet> sets;
    std::vector<RigHitCapsule> hitCapsules;
    bool autoHitCapsules = true;  // bones not in hitCapsules get their automatic one (false: none)
    std::string picker = "list";  // "humanoid" (a body diagram) or "list"

    const RigJoint* joint(std::string_view bone) const;
    // How a bone gets its hit capsules: made from the model, set here, or none.
    enum class Capsules : uint8_t { Automatic, Custom, None };
    Capsules capsulesOf(std::string_view bone) const;
    // Replaces what the rig says about a bone's hit capsules (one entry with radius 0: none; empty: nothing is said).
    void setHitCapsules(std::string_view bone, const std::vector<BoneCapsule>& capsules);
    nlohmann::json toJson() const;
    static bool fromJson(const nlohmann::json& j, Rig& out, std::string* error = nullptr);
};
bool readRig(const std::filesystem::path& path, Rig& out, std::string* error = nullptr);
bool writeRig(const std::filesystem::path& path, const Rig& rig, std::string* error = nullptr);

// A starting rig for a skeleton. Humanoid needs a complete humanoid (the skeleton's profile or bones found
// by name): limbs as two-bone chains with hinge elbows and knees, ball joints with human ranges elsewhere, a
// FABRIK spine, hand and foot IK handles, a look-at head. Chains: every chain of the skeleton (or each
// unbranched run of 3+ bones ending in a leaf) as a FABRIK chain with ball joints. False (and why) when the
// template does not fit.
bool makeRig(const Skeleton& skeleton, RigTemplate kind, Rig& out, std::string* error = nullptr);

// The rig's joint limits and hit capsules put on the skeleton (Skeleton::limits, one per bone; bones the rig does not
// name get none; Skeleton::capsules). Returns the rig's bones the skeleton lacks.
std::vector<std::string> applyRig(const Rig& rig, Skeleton& skeleton);

// What a model's settings (.meta) add to its imported skeleton: the humanoid profile ("humanoid", else found
// by name when the skeleton is a complete humanoid), the chains ("chains") and the joint limits of its rig
// ("rig": an asset id, loaded through `loadRig`). Problems (a missing rig, bones it names the skeleton lacks)
// go to `warnings`.
using RigLoader = std::function<bool(uint64_t asset, Rig& out, std::string& error)>;
void applyModelSettings(Skeleton& skeleton, const nlohmann::json& meta, const RigLoader& loadRig, std::vector<std::string>* warnings = nullptr);

}  // namespace me::anim

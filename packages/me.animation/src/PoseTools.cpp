#include "me/animation/PoseTools.h"

#include <algorithm>

#include <nlohmann/json.hpp>

#include "me/animation/AnimMath.h"
#include "me/animation/AnimationClip.h"

#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"

namespace me::anim {

using nlohmann::json;

std::vector<int> mirrorMap(const Skeleton& s, const Humanoid* humanoid) {
    std::vector<int> map(s.bones.size());
    for (size_t i = 0; i < map.size(); ++i) map[i] = static_cast<int>(i);
    if (humanoid) {
        static const std::pair<HumanBone, HumanBone> kPairs[] = {
            {HumanBone::LeftShoulder, HumanBone::RightShoulder}, {HumanBone::LeftUpperArm, HumanBone::RightUpperArm},
            {HumanBone::LeftLowerArm, HumanBone::RightLowerArm}, {HumanBone::LeftHand, HumanBone::RightHand},
            {HumanBone::LeftUpperLeg, HumanBone::RightUpperLeg}, {HumanBone::LeftLowerLeg, HumanBone::RightLowerLeg},
            {HumanBone::LeftFoot, HumanBone::RightFoot},         {HumanBone::LeftToes, HumanBone::RightToes}};
        for (const auto& [l, r] : kPairs) {
            const int a = s.find((*humanoid)[l]), b = s.find((*humanoid)[r]);
            if (a >= 0 && b >= 0) map[static_cast<size_t>(a)] = b, map[static_cast<size_t>(b)] = a;
        }
    }
    // the others by their names: the same name on the other side (fingers, twist bones, ...)
    for (size_t i = 0; i < s.bones.size(); ++i) {
        if (map[i] != static_cast<int>(i)) continue;
        const std::string n = normalizeBoneName(s.bones[i].name);
        if (n.size() < 3 || n[n.size() - 2] != '.' || (n.back() != 'l' && n.back() != 'r')) continue;
        const std::string other = n.substr(0, n.size() - 1) + (n.back() == 'l' ? "r" : "l");
        for (size_t j = 0; j < s.bones.size(); ++j)
            if (j != i && normalizeBoneName(s.bones[j].name) == other) {
                map[i] = static_cast<int>(j);
                break;
            }
    }
    return map;
}

void mirrorPose(const Skeleton& s, const std::vector<int>& map, const std::vector<BoneTransform>& local, std::vector<BoneTransform>& out) {
    const size_t n = s.bones.size();
    std::vector<BoneTransform> rest(n);
    for (size_t i = 0; i < n; ++i) rest[i] = s.bones[i].rest;
    std::vector<Mat34> restModel, model;
    localToModel(s, rest, restModel);
    localToModel(s, local, model);
    auto mirrorQ = [](Quat q) { return Quat{q.x, -q.y, -q.z, q.w}; };  // the turn seen in a mirror (YZ plane)
    out = local;
    std::vector<Mat34> outModel(n);
    for (size_t b = 0; b < n; ++b) {
        const size_t p = static_cast<size_t>(map[b] >= 0 ? map[b] : static_cast<int>(b));
        // the partner's turn since its rest, mirrored, on this bone's rest
        const Quat delta = normalize(rotationOf(model[p]) * conjugate(rotationOf(restModel[p])));
        const Quat world = normalize(mirrorQ(delta) * rotationOf(restModel[b]));
        const int parent = s.bones[b].parent;
        const Quat parentRot = parent >= 0 ? rotationOf(outModel[static_cast<size_t>(parent)]) : Quat{};
        out[b].rotation = normalize(conjugate(parentRot) * world);
        if (parent < 0) {  // a root: its movement mirrored
            const Vec3 moved = model[p].translation() - restModel[p].translation();
            out[b].translation = restModel[b].translation() + Vec3{-moved.x, moved.y, moved.z};
        } else {
            out[b].translation = local[b].translation;  // the bone's own offset (its length)
        }
        out[b].scale = local[p].scale;
        outModel[b] = parent >= 0 ? outModel[static_cast<size_t>(parent)] * toMatrix(out[b]) : toMatrix(out[b]);
    }
}

json PoseLibrary::toJson() const {
    json poseList = json::array();
    for (const LibraryPose& p : poses) {
        json bones = json::object();
        for (const auto& [name, t] : p.bones)
            bones[name] = {{"t", {t.translation.x, t.translation.y, t.translation.z}},
                           {"r", {t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w}},
                           {"s", {t.scale.x, t.scale.y, t.scale.z}}};
        poseList.push_back({{"name", p.name}, {"bones", std::move(bones)}});
    }
    return json{{"version", 1}, {"skeleton", AssetDatabase::idToString(skeleton)}, {"poses", std::move(poseList)}};
}

bool PoseLibrary::fromJson(const json& j, PoseLibrary& out, std::string* error) {
    if (!j.is_object()) {
        if (error) *error = "not a pose library";
        return false;
    }
    out = PoseLibrary{};
    out.skeleton = AssetDatabase::idFromString(j.value("skeleton", std::string()));
    auto vec = [](const json& a, Vec3 fallback) {
        return a.is_array() && a.size() == 3 ? Vec3{a[0].get<float>(), a[1].get<float>(), a[2].get<float>()} : fallback;
    };
    for (const json& pj : j.value("poses", json::array())) {
        if (!pj.is_object()) continue;
        LibraryPose p;
        p.name = pj.value("name", std::string());
        const json bones = pj.value("bones", json::object());  // kept: items() refers to it
        for (const auto& [name, bj] : bones.items()) {
            BoneTransform t;
            t.translation = vec(bj.value("t", json()), {});
            t.scale = vec(bj.value("s", json()), {1, 1, 1});
            const json r = bj.value("r", json());
            if (r.is_array() && r.size() == 4) t.rotation = normalize(Quat{r[0].get<float>(), r[1].get<float>(), r[2].get<float>(), r[3].get<float>()});
            p.bones.emplace_back(name, t);
        }
        out.poses.push_back(std::move(p));
    }
    return true;
}

bool readPoseLibrary(const std::filesystem::path& path, PoseLibrary& out, std::string* error) {
    json j;
    if (!scene::readJson(path, j, error)) return false;
    return PoseLibrary::fromJson(j, out, error);
}

bool writePoseLibrary(const std::filesystem::path& path, const PoseLibrary& library, std::string* error) {
    return scene::writeJson(path, library.toJson(), error);
}

LibraryPose capturePose(const std::string& name, const Skeleton& s, const std::vector<BoneTransform>& local, const std::vector<int>& bones) {
    LibraryPose p;
    p.name = name;
    for (size_t b = 0; b < s.bones.size() && b < local.size(); ++b)
        if (bones.empty() || std::find(bones.begin(), bones.end(), static_cast<int>(b)) != bones.end()) p.bones.emplace_back(s.bones[b].name, local[b]);
    return p;
}

void blendPose(const Skeleton& s, const LibraryPose& pose, float weight, std::vector<BoneTransform>& local) {
    weight = std::clamp(weight, 0.0f, 1.0f);
    for (const auto& [name, t] : pose.bones) {
        const int b = s.find(name);
        if (b < 0 || static_cast<size_t>(b) >= local.size()) continue;
        BoneTransform& l = local[static_cast<size_t>(b)];
        l.rotation = slerp(l.rotation, t.rotation, weight);
        l.translation = lerp(l.translation, t.translation, weight);
        l.scale = lerp(l.scale, t.scale, weight);
    }
}

}  // namespace me::anim

#include "me/animation/Retarget.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>

#include <nlohmann/json.hpp>

#include "me/animation/IkSolvers.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"

namespace me::anim {

using nlohmann::json;

namespace {

const char* const kHumanNames[] = {"Hips",          "Spine",         "Chest",         "UpperChest",   "Neck",          "Head",
                                   "LeftShoulder",  "LeftUpperArm",  "LeftLowerArm",  "LeftHand",     "RightShoulder", "RightUpperArm",
                                   "RightLowerArm", "RightHand",     "LeftUpperLeg",  "LeftLowerLeg", "LeftFoot",      "LeftToes",
                                   "RightUpperLeg", "RightLowerLeg", "RightFoot",     "RightToes"};
const char* const kModes[] = {"names", "humanoid", "chains"};
const char* const kChainRotations[] = {"relative", "copy", "off"};
const char* const kChainTranslations[] = {"none", "scaled", "absolute"};

template <size_t N>
int indexOf(const std::string& s, const char* const (&names)[N], int fallback) {
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return static_cast<int>(i);
    return fallback;
}

// A name's core and side ("l", "r" or ""): normalizeBoneName without the side.
struct NameParts {
    std::string core;
    char side = 0;
};

NameParts splitName(std::string_view name) {
    std::string s(name);
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (const size_t colon = s.find_last_of(':'); colon != std::string::npos) s = s.substr(colon + 1);  // "mixamorig:"
    char side = 0;
    // prefixes of rigs
    for (const char* p : {"def-", "org-", "mch-", "bip01 ", "bip001 ", "bip01_", "j_bip_c_", "b_", "cc_base_"})
        if (s.rfind(p, 0) == 0) s = s.substr(std::char_traits<char>::length(p));
    for (auto [p, sd] : {std::pair{"j_bip_l_", 'l'}, std::pair{"j_bip_r_", 'r'}})
        if (s.rfind(p, 0) == 0) s = s.substr(std::char_traits<char>::length(p)), side = sd;
    // the side as a word, a suffix or a prefix
    if (!side) {
        for (auto [w, sd] : {std::pair{"left", 'l'}, std::pair{"right", 'r'}})
            if (const size_t at = s.find(w); at != std::string::npos) {
                s.erase(at, std::char_traits<char>::length(w));
                side = sd;
                break;
            }
    }
    if (!side && s.size() > 2) {
        const char last = s.back(), sep = s[s.size() - 2];
        if ((last == 'l' || last == 'r') && (sep == '_' || sep == '.' || sep == ' ' || sep == '-')) side = last, s.resize(s.size() - 2);
    }
    if (!side && s.size() > 2 && (s[0] == 'l' || s[0] == 'r') && (s[1] == '_' || s[1] == '.' || s[1] == ' ')) side = s[0], s = s.substr(2);
    std::string core;
    for (char c : s)
        if (std::isalnum(static_cast<unsigned char>(c))) core += c;
    return {core, side};
}

std::vector<Mat34> restModel(const Skeleton& s) {
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(s, rest, model);
    return model;
}

int depthOf(const Skeleton& s, int b) {
    int d = 0;
    for (int p = s.bones[static_cast<size_t>(b)].parent; p >= 0; p = s.bones[static_cast<size_t>(p)].parent) ++d;
    return d;
}

}  // namespace

const char* humanBoneName(HumanBone b) { return kHumanNames[static_cast<size_t>(b)]; }

bool humanBoneRequired(HumanBone b) {
    switch (b) {
        case HumanBone::Chest:
        case HumanBone::UpperChest:
        case HumanBone::Neck:
        case HumanBone::LeftShoulder:
        case HumanBone::RightShoulder:
        case HumanBone::LeftToes:
        case HumanBone::RightToes: return false;
        default: return true;
    }
}

size_t Humanoid::mapped() const {
    return static_cast<size_t>(std::count_if(bones.begin(), bones.end(), [](const std::string& s) { return !s.empty(); }));
}

bool Humanoid::complete() const {
    for (size_t i = 0; i < kHumanBones; ++i)
        if (humanBoneRequired(static_cast<HumanBone>(i)) && bones[i].empty()) return false;
    return true;
}

json Humanoid::toJson() const {
    json j = json::object();
    for (size_t i = 0; i < kHumanBones; ++i)
        if (!bones[i].empty()) j[kHumanNames[i]] = bones[i];
    return j;
}

Humanoid Humanoid::fromJson(const json& j) {
    Humanoid h;
    if (!j.is_object()) return h;
    for (size_t i = 0; i < kHumanBones; ++i) h.bones[i] = j.value(kHumanNames[i], std::string());
    return h;
}

std::string normalizeBoneName(std::string_view name) {
    const NameParts p = splitName(name);
    return p.side ? p.core + "." + p.side : p.core;
}

std::vector<std::pair<std::string, std::string>> autoMapNames(const Skeleton& source, const Skeleton& target) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const Bone& t : target.bones) {
        const std::string n = normalizeBoneName(t.name);
        for (const Bone& s : source.bones)
            if (normalizeBoneName(s.name) == n) {
                out.emplace_back(s.name, t.name);
                break;
            }
    }
    return out;
}

Humanoid humanoidOf(const Skeleton& s) {
    if (!s.hasHumanoid()) return detectHumanoid(s);
    Humanoid h;
    for (size_t b = 0; b < kHumanBones; ++b)
        if (const int i = s.humanoid[b]; i >= 0 && static_cast<size_t>(i) < s.bones.size()) h.bones[b] = s.bones[static_cast<size_t>(i)].name;
    return h;
}

void setHumanoid(Skeleton& s, const Humanoid& h) {
    for (size_t b = 0; b < kHumanBones; ++b) s.humanoid[b] = h.bones[b].empty() ? -1 : s.find(h.bones[b]);
}

Humanoid detectHumanoid(const Skeleton& s) {
    Humanoid h;
    std::vector<NameParts> parts;
    for (const Bone& b : s.bones) parts.push_back(splitName(b.name));
    auto find = [&](std::initializer_list<const char*> cores, char side) -> int {
        for (const char* c : cores)
            for (size_t i = 0; i < parts.size(); ++i)
                if (parts[i].core == c && parts[i].side == side) return static_cast<int>(i);
        return -1;
    };
    auto set = [&](HumanBone b, int index) {
        if (index >= 0) h[b] = s.bones[static_cast<size_t>(index)].name;
    };
    int hips = find({"hips", "pelvis", "hip"}, 0);
    if (hips < 0 && find({"spine001"}, 0) >= 0) hips = find({"spine"}, 0);  // Rigify: DEF-spine is the hips
    const int head = find({"head"}, 0);
    int neck = find({"neck", "neck01", "neck1"}, 0);
    set(HumanBone::Hips, hips);
    set(HumanBone::Head, head);
    set(HumanBone::Neck, neck);
    // the spine: the bones between the hips and the neck (or the head)
    if (hips >= 0 && (neck >= 0 || head >= 0)) {
        const int top = neck >= 0 ? neck : head;
        std::vector<int> path;
        for (int b = s.bones[static_cast<size_t>(top)].parent; b >= 0 && b != hips; b = s.bones[static_cast<size_t>(b)].parent) path.push_back(b);
        std::reverse(path.begin(), path.end());
        if (!path.empty()) set(HumanBone::Spine, path[0]);
        if (path.size() >= 2) set(HumanBone::Chest, path[1]);
        if (path.size() >= 3) set(HumanBone::UpperChest, path.back());
    }
    for (char side : {'l', 'r'}) {
        const bool l = side == 'l';
        set(l ? HumanBone::LeftShoulder : HumanBone::RightShoulder, find({"shoulder", "clavicle", "collar"}, side));
        set(l ? HumanBone::LeftUpperArm : HumanBone::RightUpperArm, find({"upperarm", "arm", "uparm"}, side));
        set(l ? HumanBone::LeftLowerArm : HumanBone::RightLowerArm, find({"lowerarm", "forearm", "elbow"}, side));
        set(l ? HumanBone::LeftHand : HumanBone::RightHand, find({"hand", "wrist"}, side));
        set(l ? HumanBone::LeftUpperLeg : HumanBone::RightUpperLeg, find({"upperleg", "upleg", "thigh"}, side));
        set(l ? HumanBone::LeftLowerLeg : HumanBone::RightLowerLeg, find({"lowerleg", "leg", "calf", "shin"}, side));
        set(l ? HumanBone::LeftFoot : HumanBone::RightFoot, find({"foot", "ankle"}, side));
        set(l ? HumanBone::LeftToes : HumanBone::RightToes, find({"toebase", "toe", "toes", "ball"}, side));
    }
    return h;
}

const char* retargetModeName(RetargetMode m) { return kModes[static_cast<size_t>(m)]; }

json RetargetProfile::toJson() const {
    json namesJson = json::array();
    for (const auto& [s, t] : names) namesJson.push_back({s, t});
    auto chainsOf = [](const std::vector<BoneChainDef>& list) {
        json a = json::array();
        for (const BoneChainDef& c : list) a.push_back({{"name", c.name}, {"start", c.start}, {"end", c.end}});
        return a;
    };
    json maps = json::array();
    for (const ChainMap& m : chains)
        maps.push_back({{"source", m.source},
                        {"target", m.target},
                        {"rotation", kChainRotations[static_cast<size_t>(m.rotation)]},
                        {"translation", kChainTranslations[static_cast<size_t>(m.translation)]},
                        {"ik", m.ik}});
    return json{{"version", 1},
                {"mode", retargetModeName(mode)},
                {"source", AssetDatabase::idToString(source)},
                {"target", AssetDatabase::idToString(target)},
                {"names", namesJson},
                {"sourceHumanoid", sourceHumanoid.toJson()},
                {"targetHumanoid", targetHumanoid.toJson()},
                {"sourceChains", chainsOf(sourceChains)},
                {"targetChains", chainsOf(targetChains)},
                {"chains", maps},
                {"scaleHips", scaleHips},
                {"footIk", footIk}};
}

bool RetargetProfile::fromJson(const json& j, RetargetProfile& out, std::string* error) {
    if (!j.is_object()) {
        if (error) *error = "not a retarget profile";
        return false;
    }
    out = RetargetProfile{};
    out.mode = static_cast<RetargetMode>(indexOf(j.value("mode", std::string("humanoid")), kModes, 1));
    out.source = AssetDatabase::idFromString(j.value("source", std::string()));
    out.target = AssetDatabase::idFromString(j.value("target", std::string()));
    for (const json& p : j.value("names", json::array()))
        if (p.is_array() && p.size() == 2 && p[0].is_string() && p[1].is_string()) out.names.emplace_back(p[0].get<std::string>(), p[1].get<std::string>());
    out.sourceHumanoid = Humanoid::fromJson(j.value("sourceHumanoid", json::object()));
    out.targetHumanoid = Humanoid::fromJson(j.value("targetHumanoid", json::object()));
    auto chainsFrom = [](const json& a, std::vector<BoneChainDef>& list) {
        if (!a.is_array()) return;
        for (const json& c : a)
            if (c.is_object()) list.push_back({c.value("name", std::string()), c.value("start", std::string()), c.value("end", std::string())});
    };
    chainsFrom(j.value("sourceChains", json::array()), out.sourceChains);
    chainsFrom(j.value("targetChains", json::array()), out.targetChains);
    for (const json& m : j.value("chains", json::array())) {
        if (!m.is_object()) continue;
        ChainMap c;
        c.source = m.value("source", std::string());
        c.target = m.value("target", std::string());
        c.rotation = static_cast<ChainRotation>(indexOf(m.value("rotation", std::string("relative")), kChainRotations, 0));
        c.translation = static_cast<ChainTranslation>(indexOf(m.value("translation", std::string("none")), kChainTranslations, 0));
        c.ik = m.value("ik", false);
        out.chains.push_back(std::move(c));
    }
    out.scaleHips = j.value("scaleHips", true);
    out.footIk = j.value("footIk", false);
    return true;
}

bool readRetargetProfile(const std::filesystem::path& path, RetargetProfile& out, std::string* error) {
    json j;
    if (!scene::readJson(path, j, error)) return false;
    return RetargetProfile::fromJson(j, out, error);
}

bool writeRetargetProfile(const std::filesystem::path& path, const RetargetProfile& profile, std::string* error) {
    return scene::writeJson(path, profile.toJson(), error);
}

// ------------------------------------------------------------------ the retargeting

namespace {

struct Pair {
    int source = -1, target = -1;
};

// Spreads the bend of a source chain over a target chain with another number of bones: each target bone
// takes the source bones' rotations (relative to their rest) that fall in its share of the chain's length.
struct ChainPlan {
    std::vector<int> source, target;
    std::vector<float> su, tu;  // where each bone starts along its chain (0..1), and 1 at the end
    ChainMap map;
    float lengthRatio = 1.0f;
};

std::vector<float> chainStarts(const std::vector<int>& chain, const std::vector<Mat34>& rest, float& total) {
    std::vector<float> len(chain.size(), 0.0f);
    total = 0.0f;
    for (size_t i = 0; i + 1 < chain.size(); ++i) total += len[i] = std::sqrt(distanceSq(rest[static_cast<size_t>(chain[i + 1])].translation(), rest[static_cast<size_t>(chain[i])].translation()));
    // the last bone gets the length of the one before it (a tip has no child to measure)
    if (chain.size() >= 2) total += len.back() = len[chain.size() - 2];
    else total = len.back() = 1.0f;
    std::vector<float> u(chain.size() + 1, 0.0f);
    float acc = 0.0f;
    for (size_t i = 0; i < chain.size(); ++i) {
        u[i] = total > 0 ? acc / total : static_cast<float>(i) / static_cast<float>(chain.size());
        acc += len[i];
    }
    u[chain.size()] = 1.0f;
    return u;
}

}  // namespace

bool retargetClip(const AnimationClip& clip, const Skeleton& src, const Skeleton& dst, const RetargetProfile& profile, AnimationClip& out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const std::vector<Mat34> srcRest = restModel(src), dstRest = restModel(dst);
    std::vector<Pair> pairs;
    std::vector<ChainPlan> plans;
    int hipsSrc = -1, hipsDst = -1;
    float scale = 1.0f;
    std::vector<Quat> align(dst.bones.size());  // per target bone: its rest turned to point where the source's does
    auto add = [&](const std::string& s, const std::string& d) {
        const int si = src.find(s), di = dst.find(d);
        if (si >= 0 && di >= 0 && std::none_of(pairs.begin(), pairs.end(), [&](const Pair& p) { return p.target == di; })) pairs.push_back({si, di});
    };
    if (profile.mode == RetargetMode::Names) {
        for (const auto& [s, d] : profile.names.empty() ? autoMapNames(src, dst) : profile.names) add(s, d);
        if (pairs.empty()) return fail("no bones in common (the name table is empty)");
        // the hips: the shallowest mapped bone; scaled by the hip height
        const Pair* top = &pairs.front();
        for (const Pair& p : pairs)
            if (depthOf(dst, p.target) < depthOf(dst, top->target)) top = &p;
        hipsSrc = top->source, hipsDst = top->target;
        const float hs = srcRest[static_cast<size_t>(hipsSrc)].translation().y, hd = dstRest[static_cast<size_t>(hipsDst)].translation().y;
        if (profile.scaleHips && hs > 1e-4f && hd > 1e-4f) scale = hd / hs;
    } else if (profile.mode == RetargetMode::Humanoid) {
        const Humanoid hs = profile.sourceHumanoid.mapped() ? profile.sourceHumanoid : humanoidOf(src);
        const Humanoid hd = profile.targetHumanoid.mapped() ? profile.targetHumanoid : humanoidOf(dst);
        if (!hs.complete()) return fail("the source is not a complete humanoid (set its bones in the Retarget window)");
        if (!hd.complete()) return fail("the target is not a complete humanoid (set its bones in the Retarget window)");
        for (size_t i = 0; i < kHumanBones; ++i)
            if (!hs.bones[i].empty() && !hd.bones[i].empty()) add(hs.bones[i], hd.bones[i]);
        hipsSrc = src.find(hs[HumanBone::Hips]);
        hipsDst = dst.find(hd[HumanBone::Hips]);
        // rest poses aligned: each bone's direction to its next humanoid bone made the same as the source's
        static const std::pair<HumanBone, HumanBone> kNext[] = {
            {HumanBone::Hips, HumanBone::Spine},           {HumanBone::Spine, HumanBone::Chest},         {HumanBone::Chest, HumanBone::UpperChest},
            {HumanBone::Neck, HumanBone::Head},            {HumanBone::LeftShoulder, HumanBone::LeftUpperArm},
            {HumanBone::LeftUpperArm, HumanBone::LeftLowerArm}, {HumanBone::LeftLowerArm, HumanBone::LeftHand},
            {HumanBone::RightShoulder, HumanBone::RightUpperArm}, {HumanBone::RightUpperArm, HumanBone::RightLowerArm},
            {HumanBone::RightLowerArm, HumanBone::RightHand}, {HumanBone::LeftUpperLeg, HumanBone::LeftLowerLeg},
            {HumanBone::LeftLowerLeg, HumanBone::LeftFoot}, {HumanBone::LeftFoot, HumanBone::LeftToes},
            {HumanBone::RightUpperLeg, HumanBone::RightLowerLeg}, {HumanBone::RightLowerLeg, HumanBone::RightFoot},
            {HumanBone::RightFoot, HumanBone::RightToes}};
        for (const auto& [a, b] : kNext) {
            const int sa = src.find(hs[a]), sb = src.find(hs[b]), da = dst.find(hd[a]), db = dst.find(hd[b]);
            if (sa < 0 || sb < 0 || da < 0 || db < 0) continue;
            const Vec3 sd = srcRest[static_cast<size_t>(sb)].translation() - srcRest[static_cast<size_t>(sa)].translation();
            const Vec3 dd = dstRest[static_cast<size_t>(db)].translation() - dstRest[static_cast<size_t>(da)].translation();
            if (lengthSq(sd) > 1e-10f && lengthSq(dd) > 1e-10f) align[static_cast<size_t>(da)] = rotationBetween(dd, sd);
        }
        // hands (no next bone): their arm's alignment
        for (auto [hand, arm] : {std::pair{HumanBone::LeftHand, HumanBone::LeftLowerArm}, std::pair{HumanBone::RightHand, HumanBone::RightLowerArm}}) {
            const int dh = dst.find(hd[hand]), da = dst.find(hd[arm]);
            if (dh >= 0 && da >= 0) align[static_cast<size_t>(dh)] = align[static_cast<size_t>(da)];
        }
        auto legLength = [](const Skeleton& s, const std::vector<Mat34>& rest, const Humanoid& h, bool left) {
            const int u = s.find(h[left ? HumanBone::LeftUpperLeg : HumanBone::RightUpperLeg]), l = s.find(h[left ? HumanBone::LeftLowerLeg : HumanBone::RightLowerLeg]),
                      f = s.find(h[left ? HumanBone::LeftFoot : HumanBone::RightFoot]);
            if (u < 0 || l < 0 || f < 0) return 0.0f;
            return std::sqrt(distanceSq(rest[static_cast<size_t>(u)].translation(), rest[static_cast<size_t>(l)].translation())) +
                   std::sqrt(distanceSq(rest[static_cast<size_t>(l)].translation(), rest[static_cast<size_t>(f)].translation()));
        };
        const float ls = legLength(src, srcRest, hs, true) + legLength(src, srcRest, hs, false), ld = legLength(dst, dstRest, hd, true) + legLength(dst, dstRest, hd, false);
        if (profile.scaleHips && ls > 1e-4f && ld > 1e-4f) scale = ld / ls;
    } else {  // chains
        auto chainOf = [](const Skeleton& s, const std::vector<BoneChainDef>& defs, const std::string& name) {
            for (const BoneChainDef& c : defs)
                if (c.name == name) return boneChain(s, s.find(c.start), s.find(c.end));
            return std::vector<int>{};
        };
        for (const ChainMap& m : profile.chains) {
            ChainPlan p;
            p.map = m;
            p.source = chainOf(src, profile.sourceChains, m.source);
            p.target = chainOf(dst, profile.targetChains, m.target);
            if (p.source.empty() || p.target.empty()) return fail("chain '" + m.source + "' -> '" + m.target + "' is not a chain of bones of both skeletons");
            float ts = 0, td = 0;
            p.su = chainStarts(p.source, srcRest, ts);
            p.tu = chainStarts(p.target, dstRest, td);
            p.lengthRatio = ts > 1e-6f ? td / ts : 1.0f;
            plans.push_back(std::move(p));
        }
        if (plans.empty()) return fail("no chains are mapped");
        // bones outside the chains: by their names
        for (const auto& [s, d] : autoMapNames(src, dst)) {
            const int di = dst.find(d);
            const bool inChain = std::any_of(plans.begin(), plans.end(), [&](const ChainPlan& p) { return std::find(p.target.begin(), p.target.end(), di) != p.target.end(); });
            if (!inChain) add(s, d);
        }
    }

    out = AnimationClip{};
    out.name = clip.name;
    out.nameHash = clip.nameHash;
    out.duration = clip.duration;
    out.sampleRate = clip.sampleRate;
    out.frameCount = clip.frameCount;
    out.flags = clip.flags;
    out.rootVelocity = clip.rootVelocity * scale;
    out.events = clip.events;
    out.markers = clip.markers;
    const size_t n = dst.bones.size();
    std::vector<std::vector<Quat>> rotations(n);
    std::vector<Vec3> hipsTrack;
    std::vector<char> driven(n, 0);
    for (const Pair& p : pairs) driven[static_cast<size_t>(p.target)] = 1;
    for (const ChainPlan& p : plans)
        for (int b : p.target) driven[static_cast<size_t>(b)] = 1;
    std::vector<int> sourceOf(n, -1);
    for (const Pair& p : pairs) sourceOf[static_cast<size_t>(p.target)] = p.source;
    const std::vector<int> srcMap = mapTracks(clip, src);
    // feet for IK (humanoid)
    struct Leg {
        int upper = -1, lower = -1, foot = -1, srcFoot = -1;
    };
    std::vector<Leg> legs;
    if (profile.mode == RetargetMode::Humanoid && profile.footIk) {
        const Humanoid hs = profile.sourceHumanoid.mapped() ? profile.sourceHumanoid : humanoidOf(src);
        const Humanoid hd = profile.targetHumanoid.mapped() ? profile.targetHumanoid : humanoidOf(dst);
        for (bool left : {true, false}) {
            Leg l;
            l.upper = dst.find(hd[left ? HumanBone::LeftUpperLeg : HumanBone::RightUpperLeg]);
            l.lower = dst.find(hd[left ? HumanBone::LeftLowerLeg : HumanBone::RightLowerLeg]);
            l.foot = dst.find(hd[left ? HumanBone::LeftFoot : HumanBone::RightFoot]);
            l.srcFoot = src.find(hs[left ? HumanBone::LeftFoot : HumanBone::RightFoot]);
            if (l.upper >= 0 && l.lower >= 0 && l.foot >= 0 && l.srcFoot >= 0) legs.push_back(l), driven[static_cast<size_t>(l.upper)] = driven[static_cast<size_t>(l.lower)] = 1;
        }
    }

    std::vector<BoneTransform> srcPose, dstLocal(n);
    std::vector<Mat34> srcModel, dstModel(n);
    for (uint32_t f = 0; f < clip.frameCount; ++f) {
        const float t = static_cast<float>(f) / clip.sampleRate;
        sampleClip(clip, srcMap, src, t, false, srcPose);
        localToModel(src, srcPose, srcModel);
        for (size_t b = 0; b < n; ++b) dstLocal[b] = dst.bones[b].rest;
        // chains: the bend spread along the target chain
        for (const ChainPlan& p : plans) {
            if (p.map.rotation == ChainRotation::Off) continue;
            for (size_t j = 0; j < p.target.size(); ++j) {
                const int db = p.target[j];
                if (p.map.rotation == ChainRotation::Copy) {  // the source bone at the same place of the chain
                    const size_t si = std::min(p.source.size() - 1, static_cast<size_t>(p.tu[j] * static_cast<float>(p.source.size())));
                    dstLocal[static_cast<size_t>(db)].rotation = srcPose[static_cast<size_t>(p.source[si])].rotation;
                    continue;
                }
                const float a = p.tu[j], b = p.tu[j + 1];
                Quat delta;
                for (size_t i = 0; i < p.source.size(); ++i) {
                    const float sa = p.su[i], sb = p.su[i + 1];
                    const float overlap = std::max(0.0f, std::min(b, sb) - std::max(a, sa));
                    if (overlap <= 0.0f || sb - sa <= 1e-6f) continue;
                    const int sbone = p.source[i];
                    const Quat d = normalize(conjugate(src.bones[static_cast<size_t>(sbone)].rest.rotation) * srcPose[static_cast<size_t>(sbone)].rotation);
                    delta = normalize(delta * slerp(Quat{}, d, overlap / (sb - sa)));
                }
                dstLocal[static_cast<size_t>(db)].rotation = normalize(dst.bones[static_cast<size_t>(db)].rest.rotation * delta);
            }
            const int s0 = p.source.front(), d0 = p.target.front();
            if (p.map.translation == ChainTranslation::Scaled)
                dstLocal[static_cast<size_t>(d0)].translation = dst.bones[static_cast<size_t>(d0)].rest.translation +
                                                                (srcPose[static_cast<size_t>(s0)].translation - src.bones[static_cast<size_t>(s0)].rest.translation) * p.lengthRatio;
            else if (p.map.translation == ChainTranslation::Absolute)
                dstLocal[static_cast<size_t>(d0)].translation = srcPose[static_cast<size_t>(s0)].translation;
        }
        // mapped bones: what the source bone turned in the world since its rest pose
        for (size_t b = 0; b < n; ++b) {
            const int parent = dst.bones[b].parent;
            const Mat34 parentModel = parent >= 0 ? dstModel[static_cast<size_t>(parent)] : Mat34{};
            if (const int s = sourceOf[b]; s >= 0) {
                const Quat delta = normalize(rotationOf(srcModel[static_cast<size_t>(s)]) * conjugate(rotationOf(srcRest[static_cast<size_t>(s)])));
                const Quat world = normalize(delta * align[b] * rotationOf(dstRest[b]));
                const Quat parentRot = parent >= 0 ? rotationOf(parentModel) : Quat{};
                dstLocal[b].rotation = normalize(conjugate(parentRot) * world);
                if (static_cast<int>(b) == hipsDst && hipsSrc >= 0) {  // the hips move like the source's, scaled
                    const Vec3 moved = srcModel[static_cast<size_t>(hipsSrc)].translation() - srcRest[static_cast<size_t>(hipsSrc)].translation();
                    const Vec3 at = dstRest[b].translation() + moved * scale;
                    dstLocal[b].translation = parent >= 0 ? inverse(parentModel).point(at) : at;
                }
            }
            dstModel[b] = parent >= 0 ? parentModel * toMatrix(dstLocal[b]) : toMatrix(dstLocal[b]);
        }
        // chain ends: IK to where the source's end is (reach scaled by the chains' lengths)
        for (const ChainPlan& p : plans) {
            if (!p.map.ik || p.target.size() < 2) continue;
            const Vec3 srcStart = srcModel[static_cast<size_t>(p.source.front())].translation(), srcEnd = srcModel[static_cast<size_t>(p.source.back())].translation();
            const Vec3 goal = dstModel[static_cast<size_t>(p.target.front())].translation() + (srcEnd - srcStart) * p.lengthRatio;
            solveFabrik(dst, dstLocal, p.target, goal);
            localToModel(dst, dstLocal, dstModel);
        }
        // feet: where the source's are (relative to the hips, scaled), the foot's turn kept
        for (const Leg& l : legs) {
            const Quat footWorld = rotationOf(dstModel[static_cast<size_t>(l.foot)]);
            const Vec3 fromHips = srcModel[static_cast<size_t>(l.srcFoot)].translation() - srcModel[static_cast<size_t>(hipsSrc)].translation();
            const Vec3 goal = dstModel[static_cast<size_t>(hipsDst)].translation() + fromHips * scale;
            const Vec3 knee = dstModel[static_cast<size_t>(l.lower)].translation();
            const Vec3 hip = dstModel[static_cast<size_t>(l.upper)].translation(), foot = dstModel[static_cast<size_t>(l.foot)].translation();
            const Vec3 pole = knee + (knee - (hip + foot) * 0.5f) * 4.0f;  // the way the knee points now
            solveTwoBone(dst, dstLocal, l.upper, l.lower, l.foot, goal, pole);
            localToModel(dst, dstLocal, dstModel);
            const int parent = dst.bones[static_cast<size_t>(l.foot)].parent;
            dstLocal[static_cast<size_t>(l.foot)].rotation = normalize(conjugate(rotationOf(dstModel[static_cast<size_t>(parent)])) * footWorld);
            localToModel(dst, dstLocal, dstModel);
        }
        for (size_t b = 0; b < n; ++b)
            if (driven[b]) rotations[b].push_back(dstLocal[b].rotation);
        if (hipsDst >= 0) hipsTrack.push_back(dstLocal[static_cast<size_t>(hipsDst)].translation);
    }
    for (size_t b = 0; b < n; ++b) {
        if (!driven[b] || rotations[b].empty()) continue;
        AnimationTrack t;
        t.bone = dst.bones[b].name;
        t.boneHash = dst.bones[b].nameHash;
        t.rotations = std::move(rotations[b]);
        for (size_t f = 1; f < t.rotations.size(); ++f)
            if (dot(t.rotations[f], t.rotations[f - 1]) < 0.0f) t.rotations[f] = {-t.rotations[f].x, -t.rotations[f].y, -t.rotations[f].z, -t.rotations[f].w};
        if (static_cast<int>(b) == hipsDst && !hipsTrack.empty()) t.translations = hipsTrack;
        out.tracks.push_back(std::move(t));
    }
    // chain starts that move
    for (const ChainPlan& p : plans) {
        if (p.map.translation == ChainTranslation::None) continue;
        const int d0 = p.target.front(), s0 = p.source.front();
        auto it = std::find_if(out.tracks.begin(), out.tracks.end(), [&](const AnimationTrack& t) { return t.boneHash == dst.bones[static_cast<size_t>(d0)].nameHash; });
        if (it == out.tracks.end()) continue;
        it->translations.clear();
        for (uint32_t f = 0; f < clip.frameCount; ++f) {
            sampleClip(clip, srcMap, src, static_cast<float>(f) / clip.sampleRate, false, srcPose);
            it->translations.push_back(p.map.translation == ChainTranslation::Absolute
                                           ? srcPose[static_cast<size_t>(s0)].translation
                                           : dst.bones[static_cast<size_t>(d0)].rest.translation +
                                                 (srcPose[static_cast<size_t>(s0)].translation - src.bones[static_cast<size_t>(s0)].rest.translation) * p.lengthRatio);
        }
    }
    return true;
}

}  // namespace me::anim

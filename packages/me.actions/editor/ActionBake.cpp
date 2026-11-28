// .action files: compiling into Library/Imported/<id>.action, with root motion and swept volumes baked from the
// action's clip (package me.animation, when it is there).
#include "ActionEditorShared.h"

#include <cmath>
#include <fstream>

#include <nlohmann/json.hpp>

#include "me/core/Log.h"
#include "me/editor/Platform.h"

#ifdef ME_ACTIONS_BAKE
#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/Skeleton.h"
#endif

namespace me::actions {

namespace fs = std::filesystem;

bool readActionSource(const fs::path& file, ActionDef& out, nlohmann::json* source, std::string* error) {
    std::ifstream f(file);
    if (!f) {
        if (error) *error = "cannot read " + file.string();
        return false;
    }
    nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    if (j.is_discarded()) {
        if (error) *error = file.string() + ": not valid JSON";
        return false;
    }
    if (source) *source = j;
    return parseActionJson(j, out, error);
}

bool bakeAction(ActionDef& def, uint64_t skeletonModel, std::string* error) {
#ifdef ME_ACTIONS_BAKE
    using namespace me::anim;
    const bool wantsRoot = def.rootMotionBaked;
    const bool wantsVolumes = std::any_of(def.volumes.begin(), def.volumes.end(), [](const ActionVolume& v) { return !v.bone.empty(); });
    const bool wantsAim = def.aim.enabled && def.aim.bones() > 0;
    if (!wantsRoot && !wantsVolumes && !wantsAim) return true;
    if (!def.clip) {
        if (error) *error = "nothing to bake from: the action has no clip";
        return false;
    }
    auto set = AnimationAssets::instance().clips(def.clip, ClipLoad::All);
    const AnimationClip* clip = set ? (def.clipName.empty() ? (set->clips.empty() ? nullptr : &set->clips.front()) : set->find(def.clipName)) : nullptr;
    if (!clip) {
        if (error) *error = "the clip '" + def.clipName + "' was not found (import the model first)";
        return false;
    }
    constexpr NetTime kStep = kNetSecond / 60;  // 60 samples a second
    // root motion: what the import took out of the clip (an in-place clip keeps its velocity)
    if (wantsRoot) {
        def.rootMotion.clear();
        for (NetTime t = 0;; t += kStep) {
            const NetTime p = std::min(t, def.length);
            const float clipTime = static_cast<float>(netTimeToSeconds(p)) * def.clipSpeed;
            def.rootMotion.push_back({p, clip->rootVelocity * clipTime, 0.0f});
            if (p == def.length) break;
        }
    }
    if (wantsVolumes || wantsAim) {
        auto skeleton = AnimationAssets::instance().skeleton(skeletonModel ? skeletonModel : def.clip);
        if (!skeleton) {
            if (error) *error = "no skeleton to bake the volumes with (give the model: bakeModel)";
            return false;
        }
        const std::vector<int> tracks = mapTracks(*clip, *skeleton);
        std::vector<BoneTransform> pose;
        std::vector<Mat34> model;
        for (ActionVolume& v : def.volumes) {
            if (v.bone.empty()) continue;
            const int bone = skeleton->find(v.bone);
            if (bone < 0) {
                if (error) *error = "volume '" + v.name + "': no bone '" + v.bone + "' in the skeleton";
                return false;
            }
            v.samples.clear();
            for (NetTime t = 0;; t += kStep) {
                const NetTime p = std::min(t, def.length);
                const float clipTime = static_cast<float>(netTimeToSeconds(p)) * def.clipSpeed;
                sampleClip(*clip, tracks, *skeleton, clipTime, false, pose);
                localToModel(*skeleton, pose, model);
                const Vec3 root = def.rootMotionAt(p).position;  // the clip is in place: where root motion took it
                // the segment in metres in the bone's space without the bone's scale (an imported rig's bones often carry
                // the file's unit scale, 0.01 for centimetres): the same space Attachment::bone puts a weapon in
                const Mat34& m = model[static_cast<size_t>(bone)];
                const Quat q = rotationOf(m);
                const Vec3 origin = m.translation();
                v.samples.push_back({p, origin + rotate(q, v.from) + root, origin + rotate(q, v.to) + root});
                if (p == def.length) break;
            }
        }
        // the aim's joints, at the volumes' times: where the chain's bones turn about
        def.aim.samples.clear();
        if (wantsAim) {
            int bones[kMaxAimBones] = {-1, -1, -1, -1};
            for (int i = 0; i < def.aim.bones(); ++i) {
                bones[i] = skeleton->find(def.aim.chain[static_cast<size_t>(i)]);
                if (bones[i] < 0) {
                    if (error) *error = "aim: no bone '" + def.aim.chain[static_cast<size_t>(i)] + "' in the skeleton";
                    return false;
                }
                if (i > 0 && bones[i] <= bones[i - 1]) {
                    if (error) *error = "aim: the chain's bones must be parents first ('" + def.aim.chain[static_cast<size_t>(i)] + "')";
                    return false;
                }
            }
            for (NetTime t = 0;; t += kStep) {
                const NetTime p = std::min(t, def.length);
                const float clipTime = static_cast<float>(netTimeToSeconds(p)) * def.clipSpeed;
                sampleClip(*clip, tracks, *skeleton, clipTime, false, pose);
                localToModel(*skeleton, pose, model);
                const Vec3 root = def.rootMotionAt(p).position;
                AimSample sample;
                sample.time = p;
                for (int i = 0; i < def.aim.bones(); ++i) sample.joints[i] = model[static_cast<size_t>(bones[i])].translation() + root;
                def.aim.samples.push_back(sample);
                if (p == def.length) break;
            }
        }
    }
    return true;
#else
    (void)def, (void)skeletonModel;
    if (error) *error = "baking needs package me.animation";
    return false;
#endif
}

bool compileActionFile(const fs::path& source, const fs::path& compiled, std::string* error) {
    ActionDef def;
    nlohmann::json j;
    if (!readActionSource(source, def, &j, error)) return false;
    uint64_t skeletonModel = 0;
    if (auto m = j.find("bakeModel"); m != j.end() && m->is_string()) skeletonModel = std::strtoull(m->get<std::string>().c_str(), nullptr, 16);
    std::string bakeError;
    if (!bakeAction(def, skeletonModel, &bakeError)) logWarn("actions: {}: {}", me::editor::pathToUtf8(source.filename()), bakeError);
#ifdef ME_ACTIONS_BAKE
    // no clip name: the file's first clip, as the bake and the Action window's preview take it (at run time an empty
    // name of a model file would be its bind pose)
    if (def.clip && def.clipName.empty()) {
        auto set = me::anim::AnimationAssets::instance().clips(def.clip, me::anim::ClipLoad::Metadata);
        if (set && !set->clips.empty() && !me::anim::AnimationAssets::instance().isClipFile(def.clip)) def.clipName = set->clips.front().name;
    }
#endif
    return writeActionFile(compiled, def, error);
}

void copyBakedRootMotion(const nlohmann::json& baked, nlohmann::json& doc) {
    auto from = baked.find("rootMotion");
    if (from == baked.end() || !from->is_object()) return;
    nlohmann::json& root = doc["rootMotion"];
    if (!root.is_object()) root = nlohmann::json::object();
    if (auto s = from->find("source"); s != from->end()) root["source"] = *s;
    if (auto k = from->find("keys"); k != from->end()) root["keys"] = *k;
}

std::vector<AssetId> importOutdatedActions(AssetDatabase& assets, bool force) {
    std::vector<AssetId> changed;
    for (const AssetInfo* info : assets.all()) {
        if (info->path.extension() != ".action") continue;
        const fs::path compiled = assets.importedPath(info->id, ".action");
        std::error_code ec;
        bool outdated = force || !fs::exists(compiled, ec);
        if (!outdated) outdated = fs::last_write_time(info->path, ec) > fs::last_write_time(compiled, ec);
        if (!outdated) {  // compiled by an older engine (another file version)
            ActionDef old;
            outdated = !readActionFile(compiled, old, nullptr);
        }
        if (!outdated) {  // a re-imported clip: bake again
            ActionDef def;
            if (readActionSource(info->path, def, nullptr, nullptr) && def.clip) {
                const fs::path anim = assets.importedPath(def.clip, ".anim");
                outdated = fs::exists(anim, ec) && fs::last_write_time(anim, ec) > fs::last_write_time(compiled, ec);
            }
        }
        if (!outdated) continue;
        std::string error;
        if (compileActionFile(info->path, compiled, &error)) changed.push_back(info->id);
        else {
            logError("actions: {}: {}", info->relative, error);
            fs::remove(compiled, ec);
        }
    }
    return changed;
}

}  // namespace me::actions

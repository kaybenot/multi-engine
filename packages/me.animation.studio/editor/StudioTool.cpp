// The animation_studio tool: what the Studio window does to a clip, for AI assistants (MCP) and C# editor code
// (MultiEngine.Editor.AnimationStudio): pose a bone with IK within the rig's joint limits and key it, chain clips
// (follows links, entry variants, exit poses, the sequence a clip is in), and root motion (in place, back, the speed
// from the feet). Each call reads the .clip, changes it and writes it; the editor compiles it at once.
#include <algorithm>
#include <cmath>

#include <nlohmann/json.hpp>

#include "StudioRigFiles.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipConstraints.h"
#include "me/animation/ClipSequence.h"
#include "me/animation/Inertialization.h"
#include "me/animation/RigPosing.h"
#include "me/animation/RootMotion.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorTools.h"
#include "me/editor/Platform.h"

namespace me::editor {

using namespace me::anim;
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

json vec(Vec3 v) { return json::array({v.x, v.y, v.z}); }

std::string relativePath(const AssetDatabase& assets, const fs::path& file) {
    std::string r = pathToUtf8(file.lexically_relative(assets.root()));
    std::replace(r.begin(), r.end(), '\\', '/');
    return r;
}

struct Context {
    EditorContext& editor;
    AssetDatabase& assets;
    fs::path clipPath;
    uint64_t clipId = 0;
    ClipSource clip;
    uint64_t model = 0;
    std::shared_ptr<const Skeleton> skeleton;

    fs::path resolve(const std::string& p) const {
        fs::path path = pathFromUtf8(p);
        if (path.is_relative()) path = assets.root() / path;
        return path.lexically_normal();
    }
    // The model whose skeleton the clip is posed on: `model`, else the model it was converted from.
    std::string needSkeleton(const ToolArgs& args) {
        if (args.has("model")) {
            const AssetInfo* m = assets.findByPath(resolve(args.string("model")));
            if (!m) return "no such model: " + args.string("model");
            model = m->id;
        } else {
            model = clip.source.model;
        }
        if (!model) return "this needs `model` (the skinned model the clip is for)";
        skeleton = AnimationAssets::instance().skeleton(model);
        if (!skeleton || skeleton->bones.empty()) return "the model has no skeleton";
        return {};
    }
    bool save(std::string* error) {
        if (!writeClipSource(clipPath, clip, error)) return false;
        editor.refreshAssets();  // compiles it (Library/Imported/<id>.anim)
        return true;
    }
};

// The clip's pose at `time` (its keys, compiled as the game plays them).
bool clipPose(const ClipSource& clip, const Skeleton& s, float time, std::vector<BoneTransform>& out) {
    AnimationClip compiled;
    if (!compileClip(clip, compiled)) return false;
    out.resize(s.bones.size());
    sampleClip(compiled, mapTracks(compiled, s), s, std::clamp(time, 0.0f, clip.length), false, out);
    return true;
}

json sequenceJson(Context& c) {
    std::vector<ClipSource> sources;
    std::vector<uint64_t> ids;
    std::vector<std::string> paths;
    for (const AssetInfo* info : c.assets.list(AssetType::Animation)) {
        if (info->path.extension() != ".clip") continue;
        ClipSource s;
        if (info->id == c.clipId) s = c.clip;
        else if (!readClipSource(info->path, s)) continue;
        sources.push_back(std::move(s));
        ids.push_back(info->id);
        paths.push_back(info->relative);
    }
    std::vector<std::pair<uint64_t, const ClipSource*>> clips;
    for (size_t i = 0; i < ids.size(); ++i) clips.emplace_back(ids[i], &sources[i]);
    json steps = json::array();
    const std::vector<SequenceStep> seq = buildSequence(c.clipId, clips);
    for (const SequenceStep& s : seq) {
        const size_t i = static_cast<size_t>(std::find(ids.begin(), ids.end(), s.clip) - ids.begin());
        steps.push_back({{"clip", i < paths.size() ? paths[i] : std::string()}, {"name", s.name}, {"start", s.start}, {"length", s.length},
                         {"handOver", s.handOver}});
    }
    return {{"steps", steps}, {"length", sequenceLength(seq)}};
}

}  // namespace

ToolResult runStudioTool(EditorContext& editor, const ToolArgs& args) {
    Context c{editor, editor.assets()};
    const std::string op = args.string("op");
    c.clipPath = c.resolve(args.string("clip"));
    std::string error;
    if (!readClipSource(c.clipPath, c.clip, &error)) return ToolResult::error(error.empty() ? "no such clip: " + args.string("clip") : error);
    c.clipId = c.assets.ensure(c.clipPath);
    if (c.clip.base.valid()) return ToolResult::error("a correction layer: edit it with animation_clip");

    if (op == "pose") {
        if (std::string e = c.needSkeleton(args); !e.empty()) return ToolResult::error(e);
        const Skeleton& s = *c.skeleton;
        const int bone = s.find(args.string("bone"));
        if (bone < 0) return ToolResult::error("no such bone: " + args.string("bone"));
        if (!args.has("target")) return ToolResult::error("pose needs `target` (where the bone goes, model space, meters)");
        const float time = static_cast<float>(args.number("time", 0.0));
        Rig rig;
        bool hasRig = false;
        if (const AssetInfo* m = c.assets.find(c.model))
            if (const AssetInfo* r = c.assets.find(modelRig(*m))) hasRig = readRig(r->path, rig);
        std::vector<BoneTransform> pose;
        if (!clipPose(c.clip, s, time, pose)) return ToolResult::error("the clip does not compile");
        PoseEditOptions options;
        options.limits = args.boolean("limits", true);
        options.fullBody = args.boolean("fullBody", false);
        const std::vector<int> changed = dragBone(s, hasRig ? &rig : nullptr, pose, bone, args.vec3("target"), {}, options);
        const float snap = 0.25f / std::max(c.clip.sampleRate, 1.0f);
        json keyed = json::array();
        for (int b : changed) {
            const std::string& name = s.bones[static_cast<size_t>(b)].name;
            int track = c.clip.findBone(name, BoneChannel::Rotation);
            if (track < 0) {
                SourceTrack t;
                t.bone = name;
                t.channel = BoneChannel::Rotation;
                t.curves.resize(t.curveCount());
                c.clip.tracks.push_back(std::move(t));
                track = static_cast<int>(c.clip.tracks.size()) - 1;
            }
            if (c.clip.tracks[static_cast<size_t>(track)].locked) continue;
            keyRotation(c.clip.tracks[static_cast<size_t>(track)], time, pose[static_cast<size_t>(b)].rotation, snap);
            keyed.push_back(name);
        }
        if (!c.save(&error)) return ToolResult::error(error);
        std::vector<BoneTransform> after;
        clipPose(c.clip, s, time, after);
        const Vec3 reached = bonePosition(s, after, bone);
        const Vec3 target = args.vec3("target");
        return ToolResult::json({{"keyed", keyed}, {"reached", vec(reached)}, {"miss", std::sqrt(lengthSq(reached - target))}, {"rig", hasRig}});
    }
    if (op == "follow") {
        const AssetInfo* prev = c.assets.findByPath(c.resolve(args.string("previous")));
        if (!prev) return ToolResult::error("no such clip: " + args.string("previous"));
        if (prev->id == c.clipId) return ToolResult::error("a clip cannot follow itself");
        auto it = std::find_if(c.clip.follows.begin(), c.clip.follows.end(), [&](const ClipFollow& f) { return f.clip == prev->id; });
        if (it == c.clip.follows.end()) {
            c.clip.follows.insert(c.clip.follows.begin(), ClipFollow{prev->id, std::string(), -1.0f});
            it = c.clip.follows.begin();
        }
        if (args.has("at")) it->at = static_cast<float>(args.number("at"));
        const ClipFollow follow = *it;
        json out = {{"follows", relativePath(c.assets, prev->path)}, {"at", follow.at}};
        if (args.boolean("makeEntry", false)) {
            if (std::string e = c.needSkeleton(args); !e.empty()) return ToolResult::error(e);
            auto set = AnimationAssets::instance().clips(prev->id, ClipLoad::All);
            if (!set || set->clips.empty()) return ToolResult::error("the clip before could not be loaded");
            const AnimationClip& before = set->clips[0];
            std::vector<BoneTransform> from(c.skeleton->bones.size()), start;
            sampleClip(before, mapTracks(before, *c.skeleton), *c.skeleton, handOverTime(before, follow.at), false, from);
            if (!clipPose(c.clip, *c.skeleton, 0.0f, start)) return ToolResult::error("the clip does not compile");
            const float duration = static_cast<float>(args.number("entryDuration", 0.25));
            ClipEntry e = makeEntry(*c.skeleton, from, start, prev->id, std::string(), duration);
            out["entryBones"] = e.bones.size();
            auto old = std::find_if(c.clip.entries.begin(), c.clip.entries.end(), [&](const ClipEntry& x) { return x.from == prev->id; });
            if (old != c.clip.entries.end()) *old = std::move(e);
            else c.clip.entries.push_back(std::move(e));
        }
        if (args.boolean("remove", false)) {
            c.clip.follows.erase(it);
            c.clip.entries.erase(std::remove_if(c.clip.entries.begin(), c.clip.entries.end(), [&](const ClipEntry& x) { return x.from == prev->id; }),
                                 c.clip.entries.end());
            out = {{"removed", relativePath(c.assets, prev->path)}};
        }
        if (!c.save(&error)) return ToolResult::error(error);
        return ToolResult::json(out);
    }
    if (op == "exitPose") {
        if (args.has("time")) {
            toggleExitPose(c.clip, static_cast<float>(args.number("time")), 0.5f / std::max(c.clip.sampleRate, 1.0f));
            if (!c.save(&error)) return ToolResult::error(error);
        }
        return ToolResult::json({{"exitPoses", exitPoses(c.clip)}, {"handOver", handOverTime(c.clip)}});
    }
    if (op == "sequence") return ToolResult::json(sequenceJson(c));
    if (op == "rootMotion") {
        const std::string action = args.string("action", "measure");
        if (action == "set") {
            c.clip.rootVelocity = args.vec3("velocity");
            if (!c.save(&error)) return ToolResult::error(error);
            return ToolResult::json({{"rootVelocity", vec(c.clip.rootVelocity)}});
        }
        if (std::string e = c.needSkeleton(args); !e.empty()) return ToolResult::error(e);
        const Skeleton& s = *c.skeleton;
        json out;
        if (action == "measure") {
            const RootMotionInfo info = measureRootMotion(c.clip, s);
            out = {{"bone", info.bone >= 0 ? s.bones[static_cast<size_t>(info.bone)].name : std::string()}, {"travel", vec(info.travel)},
                   {"speedInKeys", info.speed}, {"rootVelocity", vec(c.clip.rootVelocity)}, {"fromFeet", vec(rootVelocityFromFeet(c.clip, s))}};
            return ToolResult::json(out);
        }
        if (action == "inPlace") {
            const RootMotionInfo info = makeInPlace(c.clip, s);
            if (info.bone < 0) return ToolResult::error("no bone of this clip moves: nothing to take out");
            out = {{"bone", s.bones[static_cast<size_t>(info.bone)].name}, {"removed", vec(info.velocity)}};
        } else if (action == "restore") {
            if (!addRootMotion(c.clip, s)) return ToolResult::error("the clip has no root velocity, or no bone to carry it");
            out = {{"restored", true}};
        } else if (action == "fromFeet") {
            const Vec3 v = rootVelocityFromFeet(c.clip, s);
            if (lengthSq(v) < 1e-8f) return ToolResult::error("no foot stays planted long enough to measure");
            c.clip.rootVelocity = {v.x, c.clip.rootVelocity.y, v.z};
        } else {
            return ToolResult::error("unknown action: " + action);
        }
        if (!c.save(&error)) return ToolResult::error(error);
        out["rootVelocity"] = vec(c.clip.rootVelocity);
        return ToolResult::json(out);
    }
    return ToolResult::error("unknown op: " + op);
}

}  // namespace me::editor

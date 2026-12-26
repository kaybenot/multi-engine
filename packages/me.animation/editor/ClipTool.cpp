#include "ClipTool.h"

#include <algorithm>
#include <cstring>

#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipTools.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/editor/EditorContext.h"
#include "me/editor/Platform.h"
#include "me/rendering/BlendShapes.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;
using namespace me::anim;

std::string entityName(const World& world, EntityId e) {
    const ComponentId nameId = world.registry().idOf(kNameName);
    if (const auto* n = nameId != kInvalidComponent ? static_cast<const Name*>(world.get(nameId, e)) : nullptr; n && n->text[0])
        return std::string(n->text, strnlen(n->text, sizeof(n->text)));
    return "#" + std::to_string(e);
}

std::vector<EntityId> entityTree(const World& world, EntityId root) {
    std::vector<EntityId> order{root};
    for (size_t i = 0; i < order.size() && order.size() < 4096; ++i)
        for (EntityId child : attachedTo(world, order[i]))
            if (std::find(order.begin(), order.end(), child) == order.end()) order.push_back(child);
    return order;
}

EntityId findTarget(const World& world, EntityId root, uint64_t target) {
    if (target == 0) return root;
    const ComponentId id = world.registry().idOf(kAnimationTargetName);
    if (id == kInvalidComponent) return kInvalidEntity;
    for (EntityId e : entityTree(world, root))
        if (const auto* t = static_cast<const AnimationTarget*>(world.get(id, e)); t && t->id == target) return e;
    return kInvalidEntity;
}

uint64_t ensureTarget(World& world, EntityId root, EntityId part) {
    if (part == root) return 0;
    const ComponentId id = world.registry().idOf(kAnimationTargetName);
    if (id == kInvalidComponent) return 0;
    auto* t = static_cast<AnimationTarget*>(world.add(id, part));
    if (t && t->id == 0) {
        do t->id = AssetDatabase::newId();
        while (t->id == 0);
    }
    return t ? t->id : 0;
}

json addressableFields(const World& world, EntityId root) {
    const ComponentRegistry& reg = world.registry();
    const ComponentId targetId = reg.idOf(kAnimationTargetName);
    json out = json::array();
    for (EntityId e : entityTree(world, root)) {
        json ej{{"entity", e}, {"name", entityName(world, e)}};
        if (e == root) ej["target"] = "self";
        else if (const auto* t = targetId != kInvalidComponent ? static_cast<const AnimationTarget*>(world.get(targetId, e)) : nullptr)
            ej["target"] = targetToString(t->id);
        else ej["target"] = nullptr;
        json comps = json::array();
        if (const auto* list = world.componentsOf(e)) {
            std::vector<ComponentId> sorted(*list);
            std::sort(sorted.begin(), sorted.end(), [&](ComponentId a, ComponentId b) { return reg.get(a).name < reg.get(b).name; });
            for (ComponentId c : sorted) {
                const ComponentDesc& desc = reg.get(c);
                json fields = json::array();
                for (const FieldDesc& f : desc.fields) {
                    PropertyType type;
                    if (animatableField(desc.name, f, type)) fields.push_back({{"field", f.name}, {"type", propertyTypeName(type)}});
                }
                if (!fields.empty()) comps.push_back({{"component", desc.name}, {"fields", std::move(fields)}});
            }
        }
        // blend shapes: tracks on their component, whether the entity has it or not, with the shape's name as the field
        const ComponentId modelId = reg.idOf(kModelName);
        const auto* model = modelId != kInvalidComponent ? static_cast<const Model*>(world.get(modelId, e)) : nullptr;
        if (const auto shapes = model ? blendShapesOf(model->mesh) : nullptr) {
            json fields = json::array();
            for (const std::string& name : shapes->names) fields.push_back({{"field", name}, {"type", propertyTypeName(PropertyType::Float)}});
            comps.push_back({{"component", kBlendShapesName}, {"fields", std::move(fields)}});
        }
        ej["components"] = std::move(comps);
        out.push_back(std::move(ej));
    }
    return out;
}

namespace {

fs::path resolvePath(EditorContext& context, const std::string& p) {
    fs::path path = pathFromUtf8(p);
    if (path.is_relative()) path = context.project().root / path;
    return path.lexically_normal();
}

// Keys may be written short: [t, v] instead of {"t": t, "v": v}.
void normalizeKeys(json& track) {
    if (!track.contains("curves") || !track["curves"].is_array()) return;
    for (json& curve : track["curves"]) {
        if (curve.is_array()) curve = json{{"keys", curve}};  // a curve given as its key list
        if (!curve.is_object() || !curve.contains("keys")) continue;
        for (json& key : curve["keys"])
            if (key.is_array() && key.size() >= 2) key = json{{"t", key[0]}, {"v", key[1]}};
    }
}

// A prefab's entities: the one named `part` gets an AnimationTarget (written back to the file). Returns its id.
uint64_t prefabTarget(const fs::path& prefab, const std::string& part, bool& isRoot) {
    json j;
    std::string error;
    if (!scene::readJson(prefab, j, &error)) throw ToolError(error);
    json& entities = j["entities"];
    if (!entities.is_array()) throw ToolError("not a prefab: " + pathToUtf8(prefab));
    for (size_t i = 0; i < entities.size(); ++i) {
        json& comps = entities[i]["components"];
        const std::string name = comps.contains(kNameName) ? comps[kNameName].value("text", std::string()) : std::string();
        if (name != part) continue;
        isRoot = i == 0;
        if (isRoot) return 0;
        json& t = comps[kAnimationTargetName];
        uint64_t id = t.is_object() && t.contains("id") && t["id"].is_number_unsigned() ? t["id"].get<uint64_t>() : 0;
        if (id == 0) {
            do id = AssetDatabase::newId();
            while (id == 0);
            t = json{{"id", id}};
            if (!scene::writeJson(prefab, j, &error)) throw ToolError(error);
        }
        return id;
    }
    throw ToolError("the prefab has no entity named '" + part + "'");
}

// The registry's view of a track's field: its type, filled in when the track does not say.
void fillType(const ComponentRegistry& reg, json& track) {
    if (track.contains("bone") || track.contains("type")) return;
    const ComponentDesc* desc = reg.find(track.value("component", std::string()));
    if (!desc) throw ToolError("unknown component '" + track.value("component", std::string()) + "'");
    const std::string field = track.value("field", std::string());
    if (desc->name == kBlendShapesName) {  // any shape's name
        track["type"] = propertyTypeName(PropertyType::Float);
        return;
    }
    for (const FieldDesc& f : desc->fields)
        if (f.name == field) {
            PropertyType type;
            if (!animatableField(desc->name, f, type)) throw ToolError(desc->name + "." + field + " cannot be animated");
            if (track.contains("axis")) type = PropertyType::Axis;
            track["type"] = propertyTypeName(type);
            return;
        }
    throw ToolError(desc->name + " has no field '" + field + "'");
}

json sampleClip(const ClipSource& source, float time) {
    json values = json::array();
    for (const SourceTrack& t : source.tracks) {
        json v = json::array();
        if (!t.isBone() && t.type == PropertyType::Asset) {
            const int k = t.curves[0].keyAt(time);
            v.push_back(k >= 0 ? AssetDatabase::idToString(t.curves[0].keys[static_cast<size_t>(k)].asset) : std::string());
        } else {
            for (const Curve& c : t.curves) v.push_back(c.empty() ? json(nullptr) : json(c.evaluate(time)));
        }
        values.push_back({{"track", t.displayName()}, {"value", std::move(v)}});
    }
    return values;
}

}  // namespace

ToolDesc clipTool(EditorContext*& contextRef) {
    ToolDesc d;
    d.name = "animation_clip";
    d.title = "Create / change an animation clip";
    d.description =
        "Animation clips (.clip under Assets/) made in the editor: keys of bones and of any component field (a door's "
        "MultiEngine.Transform rotation, a light's intensity, fields of the game's C# components) and of blend shapes (component "
        "MultiEngine.BlendShapes, field = the shape's name, 0..1: faces, lip-sync, correctives). op 'write' (default) creates or "
        "changes the clip: name, length (s), sampleRate (30 or 60), loop, additive, afterEnd ('keep' or 'restore'), tracks (replace "
        "all) or addTracks (add / replace by address), events [{t, name, server: true = gameplay event on the server, false = "
        "cosmetic on clients, value, text}], markers [{t, name}]. A track is {bone, property: position|rotation|scale, rotation: "
        "euler (degrees x pitch, y yaw, z roll) | quaternion, curves} or {target: 'self' | AnimationTarget id, or part: the name of an "
        "entity of the tree (it gets an AnimationTarget), component, field, axis (0-2, one axis of a Vec3), type (filled in), side "
        "(auto|client|server|both), curves}; curves are [{keys: [{t, v, interp: constant|linear|cubic, tangent: clamped|auto|free|broken, "
        "in, out}]}] or short [[t, v], ...]; one curve per component (Vec3 and Euler rotations 3). 'entity' (an entity of the open "
        "scene) or 'prefab' (a prefab file) is the tree parts are looked up in. op 'fields' lists what that tree can animate. op "
        "'sample' returns every track's values at 'time'. op 'read' returns the clip. op 'tool' runs a tool on the clip: tool 'reduce' "
        "(fewer keys: positionTolerance m, angleTolerance deg, valueTolerance), 'smooth' (strength 0..1, radius keys, from, to), 'fixLoop' "
        "(frames: the end meets the start), 'trim' (from, to), 'retime' (from, to, factor), 'bake' (a correction layer or an imported clip "
        "into a .clip of its own at 'output'). base: {model: a model file, clip: its clip} makes the clip a correction layer over an "
        "imported clip (tracks then have mode additive|override, weight, from, to, blend); a new import of the model keeps the corrections. "
        "Game code plays it with Animation.Play(entity, "
        "clipAssetRef) or as a state / blend tree motion; clip events arrive as AnimationEvent.";
    d.input = ToolSchema()
                  .string("path", "The .clip, e.g. 'Assets/Animations/DoorOpen.clip' (created if missing; not needed for op 'fields')")
                  .choice("op", "write (default), fields, sample, read", {"write", "fields", "sample", "read"})
                  .integer("entity", "An entity of the open scene: its tree (self + Attachment parts)")
                  .string("prefab", "A prefab file whose tree parts are looked up in, e.g. 'Assets/Door.prefab'")
                  .string("name", "The clip's name")
                  .number("length", "Seconds")
                  .integer("sampleRate", "30 (default) or 60")
                  .boolean("loop", "Repeat (default true)")
                  .boolean("additive", "Adds to what plays under it: the bones become their change from a reference pose (an additive Animator layer adds it)")
                  .object("additiveReference", "additive: the pose the change is from, {\"model\": a model file or .clip, \"clip\": name, \"time\": seconds} (default: the clip's first frame; null clears it)")
                  .choice("afterEnd", "keep (default) or restore: fields go back to their values from before the clip", {"keep", "restore"})
                  .property("tracks", {{"type", "array"}, {"description", "Replaces every track"}, {"items", {{"type", "object"}}}})
                  .property("addTracks", {{"type", "array"}, {"description", "Adds tracks, replacing ones with the same address"}, {"items", {{"type", "object"}}}})
                  .property("events", {{"type", "array"}, {"description", "Replaces the events"}, {"items", {{"type", "object"}}}})
                  .property("markers", {{"type", "array"}, {"description", "Replaces the markers"}, {"items", {{"type", "object"}}}})
                  .number("time", "op sample: seconds")
                  .object("base", "A correction layer: {\"model\": \"Assets/.../Run.fbx\", \"clip\": \"Run\"} (null removes it)")
                  .choice("tool", "op tool: reduce, smooth, fixLoop, trim, retime, bake", {"reduce", "smooth", "fixLoop", "trim", "retime", "bake"})
                  .number("positionTolerance", "reduce: meters (default 0.002)")
                  .number("angleTolerance", "reduce: degrees (default 0.25)")
                  .number("valueTolerance", "reduce: other values (default 0.001)")
                  .number("strength", "smooth: 0..1 (default 0.5)")
                  .integer("radius", "smooth: keys on each side (default 2)")
                  .integer("frames", "fixLoop: frames the difference is spread over (default 6)")
                  .number("from", "smooth / trim / retime: seconds (default 0)")
                  .number("to", "smooth / trim / retime: seconds (default the end)")
                  .number("factor", "retime: how many times faster (default 1)")
                  .string("output", "bake: the new .clip (default '<name> (baked).clip' next to it)")
                  .string("model", "op tool with tool 'bake' and no path: a model file whose clip ('clip') becomes a .clip")
                  .string("clip", "With model: the clip's name");
    d.handler = [&contextRef](const ToolArgs& args, ToolCall&) -> ToolResult {
        EditorContext& context = *contextRef;
        AssetDatabase& assets = context.assets();
        World& world = context.editWorld();
        const std::string op = args.string("op", "write");
        EntityId root = kInvalidEntity;
        if (args.has("entity")) {
            root = static_cast<EntityId>(args.integer("entity"));
            if (!world.alive(root)) throw ToolError("no entity " + std::to_string(root) + " in the open scene");
        }
        fs::path prefab;
        if (args.has("prefab")) {
            prefab = resolvePath(context, args.string("prefab"));
            const AssetInfo* info = assets.findByPath(prefab);
            if (!info || info->type != AssetType::Prefab) throw ToolError("'" + args.string("prefab") + "' is not a prefab");
        }
        if (op == "fields") {
            if (root != kInvalidEntity) return ToolResult::json(json{{"entities", addressableFields(world, root)}});
            if (prefab.empty()) throw ToolError("op 'fields' needs 'entity' or 'prefab'");
            json j;
            std::string error;
            if (!scene::readJson(prefab, j, &error)) throw ToolError(error);
            World temp(context.registry());
            const std::vector<EntityId> created = scene::loadPrefabEntities(temp, j);
            if (created.empty()) throw ToolError("an empty prefab");
            return ToolResult::json(json{{"entities", addressableFields(temp, created.front())}});
        }
        if (op == "tool" && args.string("tool", "") == "bake" && args.has("model")) {  // an imported clip into a .clip of its own
            const AssetInfo* info = assets.findByPath(resolvePath(context, args.string("model")));
            if (!info) info = assets.find(AssetDatabase::idFromString(args.string("model")));
            if (!info || info->type != AssetType::Model) throw ToolError("'" + args.string("model") + "' is not a model file");
            auto set = AnimationAssets::instance().clips(info->id, ClipLoad::All);
            const AnimationClip* c = set ? (args.string("clip", "").empty() ? (set->clips.empty() ? nullptr : &set->clips.front()) : set->find(args.string("clip"))) : nullptr;
            if (!c) throw ToolError("no clip '" + args.string("clip", "") + "' in " + info->relative);
            ClipSource baked = sourceFromClip(*c);
            const ReduceResult r = reduceKeys(baked, ReduceSettings{});
            const fs::path output = args.has("output") ? resolvePath(context, args.string("output")) : info->path.parent_path() / pathFromUtf8(c->name + ".clip");
            baked.name = pathToUtf8(output.stem());
            std::string error;
            if (!writeClipSource(output, baked, &error)) throw ToolError(error);
            context.refreshAssets();
            return ToolResult::json(json{{"path", pathToUtf8(output.lexically_relative(context.project().root).generic_u8string())}, {"keysBefore", r.keysBefore}, {"keys", r.keysAfter}});
        }
        const fs::path path = resolvePath(context, args.string("path"));
        if (path.extension() != ".clip") throw ToolError("The path must end with .clip.");
        const auto rel = path.lexically_relative(assets.assetsDir().lexically_normal());
        if (rel.empty() || *rel.begin() == "..") throw ToolError("The clip must be under Assets/.");
        std::error_code ec;
        ClipSource clip;
        clip.name = pathToUtf8(path.stem());
        if (fs::exists(path, ec)) {
            std::string error;
            if (!readClipSource(path, clip, &error)) throw ToolError(error);
        } else if (op != "write") {
            throw ToolError("no such clip: " + args.string("path"));
        }
        if (op == "read") return ToolResult::json(clip.toJson());
        if (op == "tool") {
            const std::string tool = args.string("tool", "");
            const float from = static_cast<float>(args.number("from", 0.0)), to = static_cast<float>(args.number("to", clip.length));
            json out = json::object();
            if (tool == "reduce") {
                ReduceSettings rs;
                rs.positionTolerance = static_cast<float>(args.number("positionTolerance", rs.positionTolerance));
                rs.angleTolerance = static_cast<float>(args.number("angleTolerance", rs.angleTolerance));
                rs.valueTolerance = static_cast<float>(args.number("valueTolerance", rs.valueTolerance));
                const ReduceResult r = reduceKeys(clip, rs);
                out = {{"keysBefore", r.keysBefore}, {"keysAfter", r.keysAfter}, {"maxPositionError", r.maxPositionError}, {"maxAngleError", r.maxAngleError},
                       {"maxValueError", r.maxValueError}};
            } else if (tool == "smooth") {
                smoothKeys(clip, {}, static_cast<float>(args.number("strength", 0.5)), static_cast<int>(args.integer("radius", 2)), from, to);
            } else if (tool == "fixLoop") {
                fixLoop(clip, static_cast<int>(args.integer("frames", 6)));
            } else if (tool == "trim") {
                trimClip(clip, from, to);
            } else if (tool == "retime") {
                retimeRange(clip, from, to, static_cast<float>(args.number("factor", 1.0)));
            } else if (tool == "bake") {
                AnimationClip compiled;
                std::string error;
                if (!compileLayered(clip, projectBaseResolver(), compiled, &error)) throw ToolError(error);
                ClipSource baked = sourceFromClip(compiled);
                const ReduceResult r = reduceKeys(baked, ReduceSettings{});
                fs::path output = args.has("output") ? resolvePath(context, args.string("output")) : path.parent_path() / pathFromUtf8(clip.name + " (baked).clip");
                baked.name = pathToUtf8(output.stem());
                if (!writeClipSource(output, baked, &error)) throw ToolError(error);
                context.refreshAssets();
                return ToolResult::json(json{{"path", pathToUtf8(output.lexically_relative(context.project().root).generic_u8string())}, {"keys", r.keysAfter}, {"tracks", baked.tracks.size()}});
            } else {
                throw ToolError("tool is reduce, smooth, fixLoop, trim, retime or bake");
            }
            std::string error;
            if (!writeClipSource(path, clip, &error)) throw ToolError(error);
            context.refreshAssets();
            out["tool"] = tool;
            out["length"] = clip.length;
            return ToolResult::json(out);
        }
        if (op == "sample") return ToolResult::json(json{{"time", args.number("time", 0.0)}, {"values", sampleClip(clip, static_cast<float>(args.number("time", 0.0)))}});

        // ---- write
        json j = clip.toJson();
        if (args.has("name")) j["name"] = args.string("name");
        if (args.has("length")) j["length"] = args.number("length");
        if (args.has("sampleRate")) j["sampleRate"] = args.integer("sampleRate");
        if (args.has("loop")) j["loop"] = args.boolean("loop", true);
        if (args.has("additive")) j["additive"] = args.boolean("additive", false);
        if (args.has("afterEnd")) j["afterEnd"] = args.string("afterEnd");
        if (args.has("events")) j["events"] = args.get("events");
        if (args.has("markers")) j["markers"] = args.get("markers");
        if (args.has("base")) {  // a correction layer over a clip of an imported model
            const json& b = args.get("base");
            if (b.is_null()) {
                j.erase("base");
            } else {
                if (!b.is_object()) throw ToolError("base is {\"model\": ..., \"clip\": ...}");
                const std::string ref = b.value("model", std::string());
                AssetId model = AssetDatabase::idFromString(ref);
                if (!model || !assets.find(model)) {
                    const AssetInfo* info = assets.findByPath(resolvePath(context, ref));
                    if (!info || info->type != AssetType::Model) throw ToolError("'" + ref + "' is not a model file");
                    model = info->id;
                }
                j["base"] = {{"model", AssetDatabase::idToString(model)}, {"clip", b.value("clip", std::string())}};
            }
        }
        if (args.has("additiveReference")) {
            const json& r = args.get("additiveReference");
            if (r.is_null()) {
                j.erase("additiveReference");
            } else {
                if (!r.is_object()) throw ToolError("additiveReference is {\"model\": ..., \"clip\": ..., \"time\": ...}");
                const std::string ref = r.value("model", std::string());
                AssetId model = AssetDatabase::idFromString(ref);
                if (!model || !assets.find(model)) {
                    const AssetInfo* info = assets.findByPath(resolvePath(context, ref));
                    if (!info || (info->type != AssetType::Model && info->path.extension() != ".clip")) throw ToolError("'" + ref + "' is not a model file or a .clip");
                    model = info->id;
                }
                j["additiveReference"] = {{"model", AssetDatabase::idToString(model)}, {"clip", r.value("clip", std::string())}, {"time", r.value("time", 0.0)}};
            }
        }
        bool sceneChanged = false;
        auto prepare = [&](json track) {
            if (!track.is_object()) throw ToolError("Every track is an object.");
            if (track.contains("part")) {  // an entity of the tree, by name
                const std::string part = track["part"].get<std::string>();
                track.erase("part");
                if (root != kInvalidEntity) {
                    EntityId found = kInvalidEntity;
                    for (EntityId e : entityTree(world, root))
                        if (entityName(world, e) == part) found = e;
                    if (found == kInvalidEntity) throw ToolError("no entity named '" + part + "' in the tree of entity " + std::to_string(root));
                    const uint64_t id = ensureTarget(world, root, found);
                    sceneChanged |= id != 0;
                    track["target"] = targetToString(id);
                } else if (!prefab.empty()) {
                    bool isRoot = false;
                    track["target"] = targetToString(prefabTarget(prefab, part, isRoot));
                } else {
                    throw ToolError("'part' needs 'entity' or 'prefab'");
                }
                track["label"] = part;
            }
            if (!track.contains("bone") && !track.contains("target")) track["target"] = "self";
            normalizeKeys(track);
            fillType(context.registry(), track);
            return track;
        };
        if (args.has("tracks")) {
            if (!args.get("tracks").is_array()) throw ToolError("tracks must be an array.");
            json tracks = json::array();
            for (const json& t : args.get("tracks")) tracks.push_back(prepare(t));
            j["tracks"] = std::move(tracks);
        }
        if (args.has("addTracks")) {
            if (!args.get("addTracks").is_array()) throw ToolError("addTracks must be an array.");
            for (const json& t : args.get("addTracks")) {
                json track = prepare(t);
                json& list = j["tracks"];
                auto same = [&](const json& o) {
                    if (track.contains("bone")) return o.value("bone", std::string()) == track.value("bone", std::string()) && o.value("property", std::string()) == track.value("property", std::string("rotation"));
                    return !o.contains("bone") && o.value("target", std::string("self")) == track.value("target", std::string("self")) &&
                           o.value("component", std::string()) == track.value("component", std::string()) && o.value("field", std::string()) == track.value("field", std::string()) &&
                           o.value("axis", -1) == track.value("axis", -1);
                };
                auto it = std::find_if(list.begin(), list.end(), same);
                if (it != list.end()) *it = track;
                else list.push_back(track);
            }
        }
        ClipSource result;
        std::string error;
        if (!ClipSource::fromJson(j, result, &error)) throw ToolError(error);
        if (result.name.empty()) result.name = pathToUtf8(path.stem());
        const std::vector<std::string> problems = result.validate();
        fs::create_directories(path.parent_path(), ec);
        if (!writeClipSource(path, result, &error)) throw ToolError(error);
        if (sceneChanged) context.markSceneChanged();
        context.refreshAssets();  // compiles it (Library/Imported/<id>.anim)
        const AssetInfo* info = assets.findByPath(path);
        json out{{"path", info ? info->relative : pathToUtf8(path)},
                 {"assetId", info ? AssetDatabase::idToString(info->id) : ""},
                 {"name", result.name},
                 {"length", result.length},
                 {"loop", result.loop},
                 {"tracks", json::array()},
                 {"events", result.events.size()}};
        for (const SourceTrack& t : result.tracks) {
            size_t keys = 0;
            for (const Curve& c : t.curves) keys += c.keys.size();
            out["tracks"].push_back({{"track", t.displayName()}, {"keys", keys}, {"target", t.isBone() ? json(nullptr) : json(targetToString(t.target))}});
        }
        if (!problems.empty()) out["problems"] = problems;
        if (root != kInvalidEntity) {  // tracks whose part this tree does not have
            json missing = json::array();
            for (const SourceTrack& t : result.tracks)
                if (!t.isBone() && findTarget(world, root, t.target) == kInvalidEntity) missing.push_back(t.displayName());
            if (!missing.empty()) out["missingTargets"] = missing;
        }
        return ToolResult::json(out);
    };
    return d;
}

}  // namespace me::editor

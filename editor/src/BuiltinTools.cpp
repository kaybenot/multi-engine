// The editor's own tools for AI assistants (me/editor/EditorTools.h, served by the package
// me.mcp): the edited scene, components, prefabs, assets and project files. Project, scripts,
// play mode, builds, console and documentation are in BuiltinToolsProject.cpp.
//
// Every change to the edited scene is one undo step (Ctrl+Z in the editor takes it back).
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>

#include "EditorApp.h"
#include "ProjectLayout.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/netcode/NetComponents.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string lowerCase(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string_view lastPart(std::string_view full) {
    const size_t dot = full.rfind('.');
    return dot == std::string_view::npos ? full : full.substr(dot + 1);
}

bool inside(const fs::path& path, const fs::path& folder) {
    auto rel = path.lexically_normal().lexically_relative(folder.lexically_normal());
    return !rel.empty() && *rel.begin() != "..";
}

// "MultiEngine.Transform", "Transform" or "transform" -> the component.
const ComponentDesc* resolveComponent(const ComponentRegistry& reg, const std::string& name) {
    if (const ComponentDesc* d = reg.find(name)) return d;
    const std::string want = lowerCase(name);
    std::vector<const ComponentDesc*> matches;
    for (size_t i = 0; i < reg.count(); ++i) {
        const ComponentDesc& d = reg.get(static_cast<ComponentId>(i));
        if (lowerCase(d.name) == want) return &d;
        if (lowerCase(std::string(lastPart(d.name))) == want) matches.push_back(&d);
    }
    if (matches.size() == 1) return matches[0];
    if (matches.empty())
        throw ToolError("Unknown component '" + name +
                        "'. components_list shows the components of this project (the game's C# components appear after a successful script build).");
    std::string names;
    for (const ComponentDesc* d : matches) names += (names.empty() ? "" : ", ") + d->name;
    throw ToolError("'" + name + "' is ambiguous (" + names + "): use the full name.");
}

const FieldDesc* findField(const ComponentDesc& desc, const std::string& name) {
    for (const FieldDesc& f : desc.fields)
        if (f.name == name) return &f;
    const std::string want = lowerCase(name);
    for (const FieldDesc& f : desc.fields)
        if (lowerCase(f.name) == want) return &f;
    return nullptr;
}

std::string fieldTypeName(const FieldDesc& f) {
    switch (f.kind) {
        case FieldKind::Bool: return "bool";
        case FieldKind::Int: return "int" + std::to_string(f.size * 8);
        case FieldKind::UInt: return "uint" + std::to_string(f.size * 8);
        case FieldKind::Float: return f.size == 8 ? "double" : "float";
        case FieldKind::Vec3: return "vec3 [x, y, z]";
        case FieldKind::Quat: return "rotation: quaternion [x, y, z, w], or {\"yaw\": deg, \"pitch\": deg, \"roll\": deg}";
        case FieldKind::Asset: return "asset (id as 16 hex digits, or a project path like Assets/Models/Tree.fbx)";
        case FieldKind::String: return "string (at most " + std::to_string(f.size - 1) + " bytes)";
        case FieldKind::Curve:
            return "curve: [[x, y], ...] for straight lines, or keys {\"t\", \"v\", \"interp\": constant|linear|cubic, \"tangent\": clamped|auto|free|broken, "
                   "\"in\", \"out\" (slopes)}; {\"before\"/\"after\": hold|loop|pingPong|extend, \"keys\": [...]} sets what it does outside its keys";
        case FieldKind::Raw:
        default: return "raw (" + std::to_string(f.size) + " bytes as hex)";
    }
}

const char* syncName(SyncMode m) {
    switch (m) {
        case SyncMode::Unreliable: return "replicated, unreliable";
        case SyncMode::Reliable: return "replicated, reliable";
        case SyncMode::OwnerOnly: return "replicated to the owner only";
        case SyncMode::None:
        default: return "server only";
    }
}

std::string widgetHint(const FieldWidget& w, const FieldDesc& f) {
    std::string hint;
    switch (w.kind) {
        case FieldWidget::Kind::Degrees: hint = "angle in radians (the inspector shows degrees)"; break;
        case FieldWidget::Kind::Color:
            hint = f.kind == FieldKind::UInt && f.size == 4 ? "color, uint32 0xAABBGGRR (red in the lowest byte); \"#RRGGBB\" or \"#RRGGBBAA\" is accepted"
                                                           : "color";
            break;
        case FieldWidget::Kind::Enum:
            hint = "enum:";
            for (size_t i = 0; i < w.options.size(); ++i) hint += (i ? ", " : " ") + std::to_string(i) + " = " + w.options[i];
            break;
        case FieldWidget::Kind::Checkbox: hint = "checkbox (0 or 1)"; break;
        case FieldWidget::Kind::Hidden: hint = "hidden in the inspector"; break;
        default: break;
    }
    if (w.tooltip) hint += (hint.empty() ? "" : "; ") + std::string(w.tooltip);
    return hint;
}

bool parseHexColor(const std::string& s, uint32_t& out) {
    if (s.size() != 7 && s.size() != 9) return false;
    if (s[0] != '#') return false;
    uint32_t v[4] = {0, 0, 0, 255};
    for (size_t i = 0; i * 2 + 1 < s.size(); ++i) {
        unsigned value = 0;
        for (int k = 0; k < 2; ++k) {
            const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[1 + i * 2 + k])));
            if (c >= '0' && c <= '9') value = value * 16 + (c - '0');
            else if (c >= 'a' && c <= 'f') value = value * 16 + (c - 'a' + 10);
            else return false;
        }
        v[i] = value;
    }
    out = v[0] | (v[1] << 8) | (v[2] << 16) | (v[3] << 24);
    return true;
}

std::string entityName(const World& world, EntityId e) {
    const ComponentId nameId = world.registry().idOf(kNameName);
    if (nameId == kInvalidComponent) return {};
    const auto* n = static_cast<const Name*>(world.get(nameId, e));
    return n ? std::string(n->text, strnlen(n->text, sizeof(n->text))) : std::string();
}

bool hexId(const std::string& text) {
    return text.size() == 16 && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::string readFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Folders the file tools never list or write (generated, huge, or git's own).
bool generatedFolder(const std::string& name) {
    return name == ".git" || name == "Library" || name == "Builds" || name == "obj" || name == "bin" || name == ".vs" || name == ".idea";
}

}  // namespace

// ============================================================================ helpers

void EditorApp::requireProject() const {
    if (!projectOpen_)
        throw ToolError("No project is open (the editor shows its start screen). Open one with project_open (project_list_recent lists the known ones).");
}

void EditorApp::requireEditMode() const {
    requireProject();
    if (play_.running()) throw ToolError("Play mode is running: stop it first with play_stop (the edited scene does not change during play mode).");
}

World& EditorApp::toolWorld(const std::string& name) {
    requireProject();
    if (name.empty() || name == "edit") return edit_.world();
    if (!play_.running()) throw ToolError("Play mode is not running, so only the 'edit' world exists (play_start starts it).");
    if (name == "server") {
        if (MapInstance* instance = play_.viewedInstance()) return instance->world();
        throw ToolError("The server runs no map instance right now.");
    }
    if (name.rfind("client", 0) == 0 && name.size() > 6) {
        const int index = std::atoi(name.c_str() + 6);
        if (index >= 0 && index < play_.session()->clientCount()) return play_.session()->client(index).world();
    }
    throw ToolError("Unknown world '" + name + "': use 'edit', 'server' or 'client0'..'client" + std::to_string(play_.session()->clientCount() - 1) + "'.");
}

fs::path EditorApp::projectPath(const std::string& relative, bool mustExist) const {
    requireProject();
    fs::path p = pathFromUtf8(relative);
    if (p.is_relative()) p = project_.root / p;
    p = p.lexically_normal();
    if (!p.empty() && !p.has_filename()) p = p.parent_path();  // "Assets/" -> "Assets"
    const fs::path root = project_.root.lexically_normal();
    if (p != root && !inside(p, root)) throw ToolError("'" + relative + "' is outside the project folder.");
    std::error_code ec;
    if (mustExist && !fs::exists(p, ec)) throw ToolError("'" + relative + "' does not exist (files_list shows what is there).");
    return p;
}

std::string projectRelativePath(const Project& project, const fs::path& path) {
    std::string s = pathToUtf8(path.lexically_normal().lexically_relative(project.root.lexically_normal()));
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::string EditorApp::relativePath(const fs::path& path) const { return projectRelativePath(project_, path); }

void EditorApp::commitToolChange() {
    edit_.markChanged(tools_.running().empty() ? std::string(tr("Tool")) : trf("Tool {}", tools_.running()));
    edit_.commit();
}

void EditorApp::registerBuiltinTools() {
    registerSceneTools();
    registerAssetTools();
    registerProjectTools();
    registerEngineUpdateTools();
    registerBuildTools();
    registerPlayTools();
    registerServerTools();
}

// ============================================================================ scene

void EditorApp::registerSceneTools() {
    // Short component names where they are unique ("Transform"), full names otherwise.
    auto componentLabels = [](const ComponentRegistry& reg) {
        std::map<std::string, int> count;
        for (size_t i = 0; i < reg.count(); ++i) ++count[lowerCase(std::string(lastPart(reg.get(static_cast<ComponentId>(i)).name)))];
        std::vector<std::string> labels(reg.count());
        for (size_t i = 0; i < reg.count(); ++i) {
            const std::string& full = reg.get(static_cast<ComponentId>(i)).name;
            const std::string shortName(lastPart(full));
            labels[i] = count[lowerCase(shortName)] == 1 ? shortName : full;
        }
        return labels;
    };

    auto entityJson = [this](World& world, EntityId e, bool edit) {
        json out = scene::saveEntity(world, e, true);
        if (edit)
            if (const json* missing = edit_.missing(e); missing && !missing->empty()) out["missingScripts"] = *missing;
        if (world.owner(e) != kNoClient) out["owner"] = world.owner(e);
        return out;
    };

    // Writes {"field": value, ...} into a component of `e` (added first when missing).
    auto applyComponent = [this](World& world, EntityId e, const std::string& componentName, const json& fields, std::vector<std::string>& notes) {
        const ComponentDesc* desc = resolveComponent(world.registry(), componentName);
        if (!fields.is_object() && !fields.is_null())
            throw ToolError("The value of component '" + componentName + "' must be an object of fields, e.g. {\"position\": [0, 1, 0]}.");
        auto* data = static_cast<uint8_t*>(world.add(desc->id, e));
        if (!data) throw ToolError("Cannot add " + desc->name + " to entity " + std::to_string(e) + ".");
        if (fields.is_null()) return;
        for (const auto& [fieldName, value] : fields.items()) {
            const FieldDesc* f = findField(*desc, fieldName);
            if (!f) {
                std::string names;
                for (const FieldDesc& fd : desc->fields) names += (names.empty() ? "" : ", ") + fd.name;
                throw ToolError(desc->name + " has no field '" + fieldName + "'. Its fields: " + (names.empty() ? "(none)" : names) + ".");
            }
            json v = value;
            if (f->kind == FieldKind::Asset && v.is_string() && !hexId(v.get<std::string>()) && !v.get<std::string>().empty()) {
                const fs::path p = projectPath(v.get<std::string>(), true);
                const AssetInfo* info = assets_.findByPath(p);
                if (!info) throw ToolError("'" + v.get<std::string>() + "' is not an asset (only files under Assets/ are).");
                v = AssetDatabase::idToString(info->id);
            } else if (f->kind == FieldKind::Asset && (v.is_null() || (v.is_number() && v.get<double>() == 0))) {
                v = AssetDatabase::idToString(0);
            }
            if (f->kind == FieldKind::UInt && f->size == 4 && v.is_string()) {
                uint32_t color = 0;
                if (parseHexColor(v.get<std::string>(), color)) v = color;
            }
            if (f->kind == FieldKind::String && v.is_string() && v.get<std::string>().size() >= f->size)
                notes.push_back(desc->name + "." + f->name + " was cut to " + std::to_string(f->size - 1) + " bytes");
            if (!scene::setFieldValue(*f, v, data + f->offset))
                throw ToolError(desc->name + "." + f->name + " expects " + fieldTypeName(*f) + ", got " + value.dump() + ".");
        }
    };

    tools_.add({
        .name = "scene_list_entities",
        .title = "List entities",
        .description =
            "Lists the entities of the edited scene (or of a play mode world): id, name, position and component names. "
            "Entities are ids with components (pure data); behaviour lives in C# systems. "
            "Filter by name and/or component; results are paged (limit/offset). Use scene_get_entity for all field values.",
        .input = ToolSchema()
                     .string("world", "'edit' (default: the scene being edited), or in play mode 'server', 'client0', 'client1', ...")
                     .string("name", "Only entities whose name contains this text (case-insensitive)")
                     .string("component", "Only entities that have this component (short or full name, e.g. 'Model')")
                     .string("folder", "Only entities in this Hierarchy folder and its subfolders (edit world)")
                     .integer("limit", "At most this many (default 200)")
                     .integer("offset", "Skip this many first (default 0)"),
        .readOnly = true,
        .handler =
            [this, componentLabels](const ToolArgs& args, ToolCall&) {
                World& world = toolWorld(args.string("world", "edit"));
                const ComponentRegistry& reg = world.registry();
                const std::string nameFilter = lowerCase(args.string("name", ""));
                ComponentId only = kInvalidComponent;
                if (args.has("component")) only = resolveComponent(reg, args.string("component"))->id;
                const auto labels = componentLabels(reg);
                const ComponentId transformId = reg.idOf(kTransformName);
                std::vector<EntityId> ids;
                world.forEachEntity([&](EntityId e) { ids.push_back(e); });
                std::sort(ids.begin(), ids.end());
                const int64_t limit = std::clamp<int64_t>(args.integer("limit", 200), 1, 5000);
                const int64_t offset = std::max<int64_t>(args.integer("offset", 0), 0);
                json list = json::array();
                int64_t matched = 0;
                const bool editWorld = &world == &edit_.world();
                const std::string folderFilter = args.string("folder", "");
                for (EntityId e : ids) {
                    if (only != kInvalidComponent && !world.has(only, e)) continue;
                    const std::string name = entityName(world, e);
                    if (!nameFilter.empty() && lowerCase(name).find(nameFilter) == std::string::npos) continue;
                    const std::string folder = editWorld ? edit_.meta(e).folder : std::string();
                    if (!folderFilter.empty() && folder != folderFilter && folder.rfind(folderFilter + "/", 0) != 0) continue;
                    if (matched++ < offset || static_cast<int64_t>(list.size()) >= limit) continue;
                    json item{{"id", e}, {"name", name}};
                    if (!folder.empty()) item["folder"] = folder;
                    if (const auto* t = transformId != kInvalidComponent ? static_cast<const Transform*>(world.get(transformId, e)) : nullptr)
                        item["position"] = {t->position.x, t->position.y, t->position.z};
                    json comps = json::array();
                    if (const auto* cs = world.componentsOf(e))
                        for (ComponentId c : *cs) comps.push_back(labels[c]);
                    item["components"] = std::move(comps);
                    list.push_back(std::move(item));
                }
                return ToolResult::json({{"total", matched}, {"returned", list.size()}, {"entities", std::move(list)}});
            },
    });

    tools_.add({
        .name = "scene_get_entity",
        .title = "Get entity",
        .description = "All components of one entity with every field value, as stored in scene files (angles in radians, "
                       "asset references as asset ids). 'missingScripts' lists components whose C# type is gone (data kept).",
        .input = ToolSchema().integer("id", "Entity id", true).string("world", "'edit' (default), 'server', 'client0', ..."),
        .readOnly = true,
        .handler =
            [this, entityJson](const ToolArgs& args, ToolCall&) {
                const std::string worldName = args.string("world", "edit");
                World& world = toolWorld(worldName);
                const auto e = static_cast<EntityId>(args.integer("id"));
                if (!world.alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the " + worldName + " world.");
                return ToolResult::json(entityJson(world, e, worldName == "edit"));
            },
    });

    // "Assets/Models/Tree.fbx" or an asset id -> a model or prefab asset that can be placed.
    auto resolvePlaceable = [this](const std::string& text) {
        AssetId id = hexId(text) ? AssetDatabase::idFromString(text) : 0;
        if (!id) {
            const AssetInfo* info = assets_.findByPath(projectPath(text, true));
            if (!info) throw ToolError("'" + text + "' is not an asset (only files under Assets/ are; try assets_refresh).");
            id = info->id;
        }
        const AssetInfo* info = assets_.find(id);
        if (!info || (info->type != AssetType::Model && info->type != AssetType::Prefab)) throw ToolError("'" + text + "' is not a model or a prefab.");
        return id;
    };

    tools_.add({
        .name = "scene_create_entity",
        .title = "Create entity",
        .description =
            "Creates an entity in the edited scene (one undo step) and selects it. Every entity gets Transform and Name. "
            "Optionally from an asset (a model file -> entity with a Model; a .prefab -> a copy of the prefab) and with component "
            "values: {\"Model\": {\"tint\": \"#ff8800\"}, \"Game.Shared.Spawner\": {\"MaxAlive\": 5}}. "
            "Server-side things (spawners, player starts) also get the 'ServerOnly' component; level geometry that never moves and has no "
            "game data (rocks, buildings, trees, terrain) gets 'Static' (never replicated). Positions are in metres (Y is up).",
        .input = ToolSchema()
                     .string("name", "Name shown in the hierarchy (default: 'Entity' or the asset's name)")
                     .vec3("position", "World position (default: in front of the editor camera, on the ground)")
                     .string("asset", "A model or prefab under Assets/ (path like 'Assets/Models/Tree.fbx' or asset id)")
                     .object("components", "Components to add and their field values: {\"Component\": {\"field\": value}}")
                     .boolean("select", "Select it in the editor (default true)"),
        .handler =
            [this, applyComponent, entityJson, resolvePlaceable](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                const Vec3 position = args.vec3("position", sceneView_.placementPoint());
                if (const json& comps = args.get("components"); !comps.is_null()) {
                    // all or nothing: the values are tried on a scratch entity first
                    if (!comps.is_object()) throw ToolError("'components' must be an object: {\"Component\": {\"field\": value}}");
                    World scratch(edit_.registry());
                    const EntityId s = scratch.create();
                    std::vector<std::string> ignored;
                    for (const auto& [name, fields] : comps.items()) applyComponent(scratch, s, name, fields, ignored);
                }
                EntityId e = kInvalidEntity;
                if (args.has("asset")) {
                    const std::string text = args.string("asset");
                    e = placeAsset(resolvePlaceable(text), position);
                    if (e == kInvalidEntity) throw ToolError("Could not place '" + text + "' (see console_read).");
                    if (args.has("name")) std::strncpy(edit_.world().add<Name>(e)->text, args.string("name").c_str(), sizeof(Name::text) - 1);
                } else {
                    e = edit_.createEntity(args.string("name", "Entity").c_str());
                    edit_.world().get<Transform>(e)->position = position;
                }
                std::vector<std::string> notes;
                if (const json& comps = args.get("components"); comps.is_object())
                    for (const auto& [name, fields] : comps.items()) applyComponent(edit_.world(), e, name, fields, notes);
                commitToolChange();
                if (args.boolean("select", true)) selectEntity(e);
                json out{{"id", e}, {"entity", entityJson(edit_.world(), e, true)}};
                if (!notes.empty()) out["notes"] = notes;
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "scene_update_entity",
        .title = "Update entity",
        .description =
            "Changes an entity: sets component fields (adding components that are missing), removes components, renames. "
            "Only the given fields change. In the edit world it is one undo step; in play mode worlds the change is live and "
            "lost on Stop (on 'server' it replicates to clients; on a client world it is local to that client).",
        .input = ToolSchema()
                     .integer("id", "Entity id", true)
                     .string("world", "'edit' (default), 'server', 'client0', ...")
                     .object("set", "{\"Component\": {\"field\": value}}, e.g. {\"Transform\": {\"position\": [0, 0, 5], \"yaw\": 1.57}}")
                     .stringArray("remove", "Components to remove (short or full names)")
                     .string("name", "New name"),
        .handler =
            [this, applyComponent, entityJson](const ToolArgs& args, ToolCall&) {
                const std::string worldName = args.string("world", "edit");
                const bool edit = worldName == "edit";
                if (edit) requireEditMode();
                World& world = toolWorld(worldName);
                const auto e = static_cast<EntityId>(args.integer("id"));
                if (!world.alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the " + worldName + " world.");
                // Check everything before changing anything (a typo must not leave half a change):
                // component names, then the values on a scratch entity.
                for (const std::string& name : args.strings("remove"))
                    if (!(edit && edit_.missing(e) && edit_.missing(e)->contains(name))) resolveComponent(world.registry(), name);
                const json& set = args.get("set");
                if (!set.is_null() && !set.is_object()) throw ToolError("'set' must be an object: {\"Component\": {\"field\": value}}");
                std::vector<std::string> notes;
                if (set.is_object()) {
                    World scratch(world.registry());
                    const EntityId s = scratch.create();
                    for (const auto& [name, fields] : set.items()) applyComponent(scratch, s, name, fields, notes);
                    notes.clear();
                    for (const auto& [name, fields] : set.items()) applyComponent(world, e, name, fields, notes);
                }
                for (const std::string& name : args.strings("remove")) {
                    if (edit && edit_.missing(e) && edit_.missing(e)->contains(name)) {
                        edit_.removeMissing(e, name);
                        continue;
                    }
                    world.remove(resolveComponent(world.registry(), name)->id, e);
                }
                if (args.has("name")) {
                    const ComponentId nameId = world.registry().idOf(kNameName);
                    if (auto* n = nameId != kInvalidComponent ? static_cast<Name*>(world.add(nameId, e)) : nullptr) {
                        std::memset(n->text, 0, sizeof(n->text));
                        std::strncpy(n->text, args.string("name").c_str(), sizeof(n->text) - 1);
                    }
                }
                if (edit) commitToolChange();
                json out = entityJson(world, e, edit);
                if (!notes.empty()) out["notes"] = notes;
                return ToolResult::json(out);
            },
    });

    // ---- batches: many entities in one call and one undo step (all or nothing)

    tools_.add({
        .name = "scene_create_entities",
        .title = "Create many entities",
        .description =
            "Creates many entities in the edited scene in one call and one undo step, e.g. a row of trees, a group of enemy "
            "spawners or a whole level layout. Each item is like scene_create_entity: {\"name\", \"position\", \"asset\", "
            "\"components\"}; 'defaults' holds what all items share (an item's own values win, component fields are merged). "
            "Everything is checked first: one bad item creates nothing. Returns the new ids in the order of 'entities'.",
        .input = ToolSchema()
                     .property("entities",
                               {{"type", "array"},
                                {"description", "Up to 1000 items: [{\"name\": \"Tree 1\", \"position\": [0, 0, 5]}, ...]"},
                                {"minItems", 1},
                                {"maxItems", 1000},
                                {"items",
                                 {{"type", "object"},
                                  {"properties",
                                   {{"name", {{"type", "string"}}},
                                    {"position", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                                    {"asset", {{"type", "string"}, {"description", "Model or prefab under Assets/"}}},
                                    {"folder", {{"type", "string"}, {"description", "Hierarchy folder (editor only), e.g. 'Enemies/Goblins'"}}},
                                    {"components", {{"type", "object"}, {"description", "{\"Component\": {\"field\": value}}"}}}}}}}},
                               true)
                     .object("defaults", "Shared by every item: {\"name\", \"asset\", \"components\", \"position\", \"folder\"}"),
        .handler =
            [this, applyComponent, resolvePlaceable](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                const json& items = args.get("entities");
                if (!items.is_array() || items.empty()) throw ToolError("'entities' must be a non-empty array.");
                if (items.size() > 1000) throw ToolError("At most 1000 entities per call.");
                const json defaults = args.get("defaults").is_object() ? args.get("defaults") : json::object();
                const Vec3 fallback = sceneView_.placementPoint();

                struct Plan {
                    std::string name;
                    bool hasName = false;
                    Vec3 position;
                    AssetId asset = 0;
                    json components;
                    std::string folder;
                };
                std::vector<Plan> plans;
                plans.reserve(items.size());
                World scratch(edit_.registry());
                std::vector<std::string> ignored;
                size_t index = 0;
                for (const json& item : items) {
                    const std::string where = "entities[" + std::to_string(index++) + "]: ";
                    if (!item.is_object()) throw ToolError(where + "must be an object. Nothing was created.");
                    json merged = defaults;
                    for (const auto& [key, value] : item.items()) {
                        if (key == "components" && value.is_object() && merged.contains("components") && merged["components"].is_object()) {
                            for (const auto& [comp, fields] : value.items()) {
                                json& target = merged["components"][comp];
                                if (target.is_object() && fields.is_object()) target.update(fields);
                                else target = fields;
                            }
                        } else {
                            merged[key] = value;
                        }
                    }
                    try {
                        Plan plan;
                        plan.hasName = merged.contains("name");
                        plan.name = merged.value("name", std::string("Entity"));
                        plan.position = ToolArgs(merged).vec3("position", fallback);
                        plan.folder = merged.value("folder", std::string());
                        if (merged.contains("asset") && merged["asset"].is_string()) plan.asset = resolvePlaceable(merged["asset"].get<std::string>());
                        if (merged.contains("components")) {
                            plan.components = merged["components"];
                            if (!plan.components.is_object()) throw ToolError("'components' must be an object: {\"Component\": {\"field\": value}}");
                            const EntityId test = scratch.create();
                            for (const auto& [name, fields] : plan.components.items()) applyComponent(scratch, test, name, fields, ignored);
                        }
                        plans.push_back(std::move(plan));
                    } catch (const ToolError& e) {
                        throw ToolError(where + e.what() + " Nothing was created.");
                    }
                }

                commitToolChange();  // what the user changed before stays its own undo step
                json ids = json::array();
                std::vector<std::string> notes;
                try {
                    for (Plan& plan : plans) {
                        EntityId e = kInvalidEntity;
                        if (plan.asset) {
                            e = placeAsset(plan.asset, plan.position);
                            if (e == kInvalidEntity) throw ToolError("Could not place an asset (see console_read).");
                            if (plan.hasName) {
                                Name* n = edit_.world().add<Name>(e);
                                std::memset(n->text, 0, sizeof(n->text));
                                std::strncpy(n->text, plan.name.c_str(), sizeof(Name::text) - 1);
                            }
                        } else {
                            e = edit_.createEntity(plan.name.c_str());
                            edit_.world().get<Transform>(e)->position = plan.position;
                        }
                        if (plan.components.is_object())
                            for (const auto& [name, fields] : plan.components.items()) applyComponent(edit_.world(), e, name, fields, notes);
                        EntityMeta meta = edit_.meta(e);
                        meta.folder = plan.folder;  // the Hierarchy's folder (not the one selected in the UI)
                        edit_.setMeta(e, meta);
                        ids.push_back(e);
                    }
                } catch (...) {
                    edit_.revert();
                    selection_.dropPrimary();
                    throw;
                }
                commitToolChange();
                selection_.dropPrimary();
                json out{{"created", ids}};
                if (!notes.empty()) {
                    std::sort(notes.begin(), notes.end());
                    notes.erase(std::unique(notes.begin(), notes.end()), notes.end());
                    out["notes"] = notes;
                }
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "scene_update_entities",
        .title = "Update many entities",
        .description =
            "Changes many entities in one call and one undo step. Either the same change for all 'ids' ('set' / 'remove'), "
            "or a different change per entity in 'updates': [{\"id\", \"set\", \"remove\", \"name\"}] (like scene_update_entity). "
            "Everything is checked first: one bad value changes nothing. Edit world only (play mode worlds: scene_update_entity).",
        .input = ToolSchema()
                     .integerArray("ids", "Entities that all get the same 'set' / 'remove'")
                     .object("set", "With 'ids': {\"Component\": {\"field\": value}}")
                     .stringArray("remove", "With 'ids': components to remove")
                     .property("updates",
                               {{"type", "array"},
                                {"description", "Different changes per entity: [{\"id\": 12, \"set\": {...}, \"remove\": [...], \"name\": \"...\"}]"},
                                {"items", {{"type", "object"}, {"properties", {{"id", {{"type", "integer"}}}, {"set", {{"type", "object"}}}, {"remove", {{"type", "array"}, {"items", {{"type", "string"}}}}}, {"name", {{"type", "string"}}}}}, {"required", {"id"}}}}}),
        .handler =
            [this, applyComponent](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                World& world = edit_.world();
                json updates = json::array();
                if (const json& ids = args.get("ids"); ids.is_array()) {
                    for (const json& id : ids) {
                        json u{{"id", id}};
                        if (args.has("set")) u["set"] = args.get("set");
                        if (args.has("remove")) u["remove"] = args.get("remove");
                        updates.push_back(std::move(u));
                    }
                }
                if (const json& list = args.get("updates"); list.is_array())
                    for (const json& u : list) updates.push_back(u);
                if (updates.empty()) throw ToolError("Give 'ids' with 'set' / 'remove', or 'updates'.");
                if (updates.size() > 5000) throw ToolError("At most 5000 entities per call.");

                // check everything first
                World scratch(world.registry());
                json notFound = json::array();
                std::vector<std::string> notes;
                size_t index = 0;
                for (json& u : updates) {
                    const std::string where = "update " + std::to_string(index++) + ": ";
                    try {
                        if (!u.is_object() || !u.contains("id") || !u["id"].is_number_integer()) throw ToolError("needs an integer 'id'.");
                        const auto e = static_cast<EntityId>(u["id"].get<int64_t>());
                        if (!world.alive(e)) {
                            notFound.push_back(e);
                            u["skip"] = true;
                            continue;
                        }
                        if (u.contains("remove") && !u["remove"].is_array()) throw ToolError("'remove' must be an array of component names.");
                        for (const json& name : u.value("remove", json::array()))
                            if (!(edit_.missing(e) && edit_.missing(e)->contains(name.get<std::string>())))
                                resolveComponent(world.registry(), name.get<std::string>());
                        if (u.contains("set")) {
                            if (!u["set"].is_object()) throw ToolError("'set' must be an object: {\"Component\": {\"field\": value}}");
                            const EntityId test = scratch.create();
                            for (const auto& [name, fields] : u["set"].items()) applyComponent(scratch, test, name, fields, notes);
                        }
                    } catch (const ToolError& e) {
                        throw ToolError(where + e.what() + " Nothing was changed.");
                    }
                }
                notes.clear();

                commitToolChange();
                size_t changed = 0;
                try {
                    for (const json& u : updates) {
                        if (u.value("skip", false)) continue;
                        const auto e = static_cast<EntityId>(u["id"].get<int64_t>());
                        if (u.contains("set"))
                            for (const auto& [name, fields] : u["set"].items()) applyComponent(world, e, name, fields, notes);
                        for (const json& name : u.value("remove", json::array())) {
                            const std::string n = name.get<std::string>();
                            if (edit_.missing(e) && edit_.missing(e)->contains(n)) edit_.removeMissing(e, n);
                            else world.remove(resolveComponent(world.registry(), n)->id, e);
                        }
                        if (u.contains("name") && u["name"].is_string()) {
                            const ComponentId nameId = world.registry().idOf(kNameName);
                            if (auto* n = nameId != kInvalidComponent ? static_cast<Name*>(world.add(nameId, e)) : nullptr) {
                                std::memset(n->text, 0, sizeof(n->text));
                                std::strncpy(n->text, u["name"].get<std::string>().c_str(), sizeof(n->text) - 1);
                            }
                        }
                        ++changed;
                    }
                } catch (...) {
                    edit_.revert();
                    throw;
                }
                commitToolChange();
                json out{{"updated", changed}};
                if (!notFound.empty()) out["notFound"] = notFound;
                if (!notes.empty()) {
                    std::sort(notes.begin(), notes.end());
                    notes.erase(std::unique(notes.begin(), notes.end()), notes.end());
                    out["notes"] = notes;
                }
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "scene_organize",
        .title = "Put entities in a Hierarchy folder",
        .description = "Moves entities of the edited scene into a Hierarchy folder (created when missing), e.g. 'Enemies/Goblins'; "
                       "folder '' = top level. Folders are editor-only (saved in the scene, the game never reads them): use them "
                       "to keep big scenes navigable. Also hides / locks them in the Scene view.",
        .input = ToolSchema()
                     .property("entities", {{"type", "array"}, {"items", {{"type", "integer"}}}, {"description", "Entity ids"}}, true)
                     .string("folder", "Folder path ('/' between levels); '' = top level")
                     .boolean("hidden", "Hide in the Scene view (editor only)")
                     .boolean("locked", "Not clickable in the Scene view (editor only)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                const json& list = args.get("entities");
                if (!list.is_array()) throw ToolError("'entities' must be an array of ids.");
                commitToolChange();
                size_t done = 0;
                for (const json& id : list) {
                    if (!id.is_number_integer()) continue;
                    const EntityId e = id.get<EntityId>();
                    if (!edit_.world().alive(e)) throw ToolError("No entity " + std::to_string(e) + ".");
                    EntityMeta meta = edit_.meta(e);
                    if (args.has("folder")) meta.folder = args.string("folder");
                    if (args.has("hidden")) meta.hidden = args.boolean("hidden", false);
                    if (args.has("locked")) meta.locked = args.boolean("locked", false);
                    edit_.setMeta(e, meta);
                    ++done;
                }
                commitToolChange();
                return ToolResult::json({{"changed", done}, {"folders", edit_.folders()}});
            },
    });

    tools_.add({
        .name = "scene_delete_entities",
        .title = "Delete entities",
        .description = "Deletes entities from the edited scene (one undo step for all of them).",
        .input = ToolSchema().integerArray("ids", "Entity ids", true),
        .destructive = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                const json& ids = args.get("ids");
                if (!ids.is_array()) throw ToolError("'ids' must be an array of entity ids");
                json deleted = json::array(), missing = json::array();
                for (const json& v : ids) {
                    const auto e = static_cast<EntityId>(v.get<int64_t>());
                    if (!edit_.world().alive(e)) {
                        missing.push_back(e);
                        continue;
                    }
                    edit_.destroy(e);
                    if (selection_.primary() == e) selection_.dropPrimary();
                    deleted.push_back(e);
                }
                if (!deleted.empty()) commitToolChange();
                return ToolResult::json({{"deleted", deleted}, {"notFound", missing}});
            },
    });

    tools_.add({
        .name = "scene_duplicate_entity",
        .title = "Duplicate entity",
        .description = "Copies an entity of the edited scene with all its components (one undo step) and selects the copy. "
                       "With 'positions' it makes one copy per position (e.g. a row of fences) and returns their ids.",
        .input = ToolSchema()
                     .integer("id", "Entity to copy", true)
                     .vec3("position", "Position of the copy (default: the same place)")
                     .property("positions", {{"type", "array"},
                                             {"description", "Many copies: one per position, [[x, y, z], ...] (up to 1000)"},
                                             {"items", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}}}),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                const auto e = static_cast<EntityId>(args.integer("id"));
                if (!edit_.world().alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the edited scene.");
                if (const json& positions = args.get("positions"); positions.is_array()) {
                    if (positions.size() > 1000) throw ToolError("At most 1000 copies per call.");
                    std::vector<Vec3> at;
                    for (const json& p : positions) at.push_back(ToolArgs(json{{"p", p}}).vec3("p"));
                    commitToolChange();
                    json ids = json::array();
                    for (const Vec3& p : at) {
                        const EntityId copy = edit_.duplicate(e);
                        if (copy == kInvalidEntity) {
                            edit_.revert();
                            throw ToolError("The entity could not be copied.");
                        }
                        if (Transform* t = edit_.world().get<Transform>(copy)) t->position = p;
                        ids.push_back(copy);
                    }
                    commitToolChange();
                    return ToolResult::json({{"ids", ids}});
                }
                const EntityId copy = edit_.duplicate(e);
                if (copy == kInvalidEntity) throw ToolError("The entity could not be copied.");
                if (args.has("position"))
                    if (Transform* t = edit_.world().get<Transform>(copy)) t->position = args.vec3("position");
                commitToolChange();
                selectEntity(copy);
                return ToolResult::json({{"id", copy}});
            },
    });

    tools_.add({
        .name = "scene_select",
        .title = "Select entity",
        .description = "Selects an entity in the editor (inspector shows it) and points the scene view camera at it, so the "
                       "user sees what you are talking about. id 0 clears the selection.",
        .input = ToolSchema().integer("id", "Entity id (0 = none)", true).boolean("focus", "Move the camera to it (default true)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                const auto e = static_cast<EntityId>(args.integer("id"));
                World* world = viewedWorld();
                if (e == kInvalidEntity) {
                    selectEntity(kInvalidEntity);
                    return ToolResult::text("Selection cleared.");
                }
                if (!world || !world->alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the world shown in the scene view.");
                selectEntity(e);
                if (args.boolean("focus", true)) {
                    const ComponentId tid = world->registry().idOf(kTransformName);
                    if (const auto* t = tid != kInvalidComponent ? static_cast<const Transform*>(world->get(tid, e)) : nullptr)
                        sceneView_.camera().focus(t->position, 15.0f);
                    sceneView_.focusOn(e);  // framed by its size when it was drawn last frame
                }
                return ToolResult::text("Selected " + std::to_string(e) + " (" + entityName(*world, e) + ").");
            },
    });

    tools_.add({
        .name = "scene_save",
        .title = "Save scene",
        .description = "Saves the edited scene to its file, or to a new path under Assets/ (then the scene continues there). "
                       "Optionally makes it the project's startup scene (what play mode and game builds start with).",
        .input = ToolSchema()
                     .string("path", "New file, e.g. 'Assets/Scenes/Forest.scene' (default: the current file)")
                     .boolean("setAsStartup", "Also make it the startup scene"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                if (args.has("path")) {
                    fs::path p = projectPath(args.string("path"), false);
                    if (p.extension() != ".scene") p += ".scene";
                    if (!inAssets(p)) throw ToolError("Scenes are saved under Assets/ (e.g. Assets/Scenes/Main.scene).");
                    std::error_code ec;
                    fs::create_directories(p.parent_path(), ec);
                    edit_.setFile(p);
                }
                if (edit_.file().empty()) throw ToolError("The scene has never been saved: give a path, e.g. 'Assets/Scenes/Main.scene'.");
                if (!scenes_.save()) throw ToolError("The scene could not be saved (see console_read).");
                const std::string rel = relativePath(edit_.file());
                if (args.boolean("setAsStartup", false)) maps_.setStartupScene(rel);  // the default map's first scene
                return ToolResult::json({{"path", rel}, {"entities", edit_.world().entityCount()}, {"startupScene", maps_.startupScene()}});
            },
    });

    // What to do with unsaved changes before another scene replaces the current one.
    auto resolveUnsaved = [this](const ToolArgs& args) {
        if (!edit_.dirty()) return;
        const std::string unsaved = args.string("unsaved", "fail");
        if (unsaved == "discard") return;
        if (unsaved == "save") {
            if (edit_.file().empty()) throw ToolError("The current scene was never saved: save it with scene_save and a path first.");
            if (!scenes_.save()) throw ToolError("The current scene could not be saved (see console_read).");
            return;
        }
        throw ToolError("The open scene has unsaved changes: call again with unsaved = 'save' or 'discard' (ask the user if unsure).");
    };

    tools_.add({
        .name = "scene_open",
        .title = "Open scene",
        .description = "Opens a .scene file for editing (replaces the scene being edited).",
        .input = ToolSchema()
                     .string("path", "Scene file, e.g. 'Assets/Scenes/Main.scene'", true)
                     .choice("unsaved", "If the open scene has unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"}),
        .destructive = true,
        .handler =
            [this, resolveUnsaved](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                const fs::path p = projectPath(args.string("path"), true);
                if (AssetDatabase::typeFromExtension(p) != AssetType::Scene) throw ToolError("Not a .scene file.");
                resolveUnsaved(args);
                if (!scenes_.open(p)) throw ToolError("The scene could not be opened (see console_read).");
                return ToolResult::json({{"path", relativePath(p)}, {"entities", edit_.world().entityCount()}});
            },
    });

    tools_.add({
        .name = "scene_new",
        .title = "New scene",
        .description = "Starts a new, empty, unsaved scene (save it with scene_save and a path).",
        .input = ToolSchema().choice("unsaved", "If the open scene has unsaved changes: 'fail' (default), 'save' or 'discard'", {"fail", "save", "discard"}),
        .destructive = true,
        .handler =
            [this, resolveUnsaved](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                resolveUnsaved(args);
                scenes_.newScene();
                return ToolResult::text("New scene.");
            },
    });

    tools_.add({
        .name = "scene_undo",
        .title = "Undo / redo",
        .description = "Undoes (or redoes) the last changes, the same as Ctrl+Z / Ctrl+Y in the editor: of the edited scene (each "
                       "scene tool call is one step) or of the project's files (history 'files': file_write, file_edit, file_move, "
                       "file_delete and the Project window's renames, moves, new files and deletions).",
        .input = ToolSchema()
                     .integer("steps", "How many steps (default 1)")
                     .boolean("redo", "Redo instead of undo")
                     .choice("history", "Which history (default scene)", {"scene", "files"}),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const bool files = args.string("history", "scene") == "files";
                UndoStack& stack = files ? static_cast<UndoStack&>(*filesUndo_) : static_cast<UndoStack&>(*sceneUndo_);
                if (!files) {
                    requireEditMode();
                    edit_.commit();
                }
                const int steps = static_cast<int>(std::clamp<int64_t>(args.integer("steps", 1), 1, 100));
                const bool redo = args.boolean("redo", false);
                json names = json::array();
                while (static_cast<int>(names.size()) < steps) {
                    const std::string name = redo ? stack.redoName() : stack.undoName();
                    if (!(redo ? stack.redo() : stack.undo())) break;
                    names.push_back(name);
                }
                return ToolResult::json({{"done", names.size()},
                                         {"steps", names},
                                         {"canUndo", stack.canUndo()},
                                         {"canRedo", stack.canRedo()},
                                         {"nextUndo", stack.undoName()},
                                         {"nextRedo", stack.redoName()}});
            },
    });

    tools_.add({
        .name = "components_list",
        .title = "List components",
        .description =
            "The component types this project knows (engine, packages and the game's C# [Component] structs) with their fields: "
            "type, default, how it replicates and how the inspector shows it. Read this before creating or changing entities.",
        .input = ToolSchema()
                     .string("filter", "Only components whose name contains this (case-insensitive)")
                     .boolean("fields", "Include the fields (default true)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                const ComponentRegistry& reg = edit_.registry();
                const std::string filter = lowerCase(args.string("filter", ""));
                const bool withFields = args.boolean("fields", true);
                json list = json::array();
                for (size_t i = 0; i < reg.count(); ++i) {
                    const ComponentDesc& d = reg.get(static_cast<ComponentId>(i));
                    if (!filter.empty() && lowerCase(d.name).find(filter) == std::string::npos) continue;
                    json c{{"name", d.name}, {"replicated", d.replicated()}, {"category", d.category.empty() ? std::string("Other") : d.category}};
                    if (d.alwaysRelevant) c["alwaysRelevant"] = true;
                    if (withFields) {
                        std::vector<uint8_t> defaults(d.size, 0);
                        if (d.defaults.size() == d.size) defaults = d.defaults;
                        json fields = json::array();
                        for (const FieldDesc& f : d.fields) {
                            json field{{"name", f.name}, {"type", fieldTypeName(f)}, {"sync", syncName(f.mode)}};
                            if (f.offset + f.size <= defaults.size()) field["default"] = scene::fieldValue(f, defaults.data() + f.offset);
                            if (std::string hint = widgetHint(inspector_.fieldWidget(d, f, defaults.data()), f); !hint.empty()) field["hint"] = hint;
                            fields.push_back(std::move(field));
                        }
                        c["fields"] = std::move(fields);
                    }
                    list.push_back(std::move(c));
                }
                json out{{"components", std::move(list)}};
#ifdef ME_WITH_DOTNET
                if (!managedModule_) out["note"] = "C# is not loaded: the game's components are missing until the scripts build (scripts_build).";
#endif
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "prefab_create",
        .title = "Create prefab",
        .description = "Saves an entity of the edited scene, with everything attached to it, as a prefab file (.prefab, the root's "
                       "position reset) that spawners and scene_create_entity(asset=...) can instantiate. The entities become an "
                       "instance of the new prefab; instances of other prefabs among them stay linked inside it (nested prefabs).",
        .input = ToolSchema().integer("id", "Entity id", true).string("folder", "Folder under Assets/ (default 'Assets/Prefabs')"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireEditMode();
                const auto e = static_cast<EntityId>(args.integer("id"));
                if (!edit_.world().alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the edited scene.");
                fs::path folder = projectPath(args.string("folder", "Assets/Prefabs"), false);
                if (!inAssets(folder) && folder != project_.assetsDir()) throw ToolError("Prefabs live under Assets/.");
                std::error_code ec;
                fs::create_directories(folder, ec);
                std::string name = entityName(edit_.world(), e);
                if (name.empty()) name = "Entity";
                const fs::path expected = uniquePath(folder, name, ".prefab");
                if (!createPrefabFromEntity(e, folder)) throw ToolError("The prefab could not be written (see console_read).");
                const AssetInfo* info = assets_.findByPath(expected);
                return ToolResult::json({{"path", relativePath(expected)},
                                         {"assetId", info ? AssetDatabase::idToString(info->id) : std::string()}});
            },
    });

    tools_.add({
        .name = "prefab_update_instances",
        .title = "Update prefab instances",
        .description = "Brings every prefab instance in the project's scenes, streaming cells and prefabs (nested prefabs) up to "
                       "date with its prefab, keeping each instance's overrides. The editor does this by itself when a prefab "
                       "is saved in the editor or its file changes; call it after editing .prefab files outside the editor "
                       "while it was closed.",
        .input = ToolSchema(),
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                requireEditMode();
                prefabs_.updateAll();
                return ToolResult::text("Prefab instances updated (see console_read for how many files changed).");
            },
    });
}

// ============================================================================ assets and files

void EditorApp::registerAssetTools() {
    tools_.add({
        .name = "assets_list",
        .title = "List assets",
        .description = "Files under Assets/ with their asset ids and types (Model, Prefab, Scene, Texture, Material, ShaderGraph, "
                       "Script, Audio, Text, ...). Components reference assets by id; most tools accept the path too.",
        .input = ToolSchema()
                     .string("folder", "Only under this folder (default 'Assets')")
                     .string("type", "Only this type, e.g. 'Model', 'Prefab', 'Scene'")
                     .string("filter", "Only paths containing this text (case-insensitive)")
                     .integer("limit", "At most this many (default 300)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                const fs::path folder = projectPath(args.string("folder", "Assets"), false);
                const std::string type = lowerCase(args.string("type", ""));
                const std::string filter = lowerCase(args.string("filter", ""));
                const int64_t limit = std::clamp<int64_t>(args.integer("limit", 300), 1, 5000);
                std::vector<const AssetInfo*> all = assets_.all();
                std::sort(all.begin(), all.end(), [](const AssetInfo* a, const AssetInfo* b) { return a->relative < b->relative; });
                json list = json::array();
                int64_t total = 0;
                for (const AssetInfo* a : all) {
                    if (a->type == AssetType::Folder) continue;
                    if (folder != project_.assetsDir() && !inside(a->path, folder)) continue;
                    if (!type.empty() && lowerCase(AssetDatabase::typeName(a->type)) != type) continue;
                    if (!filter.empty() && lowerCase(a->relative).find(filter) == std::string::npos) continue;
                    if (++total > limit) continue;
                    list.push_back({{"path", a->relative}, {"id", AssetDatabase::idToString(a->id)}, {"type", AssetDatabase::typeName(a->type)}});
                }
                return ToolResult::json({{"total", total}, {"assets", std::move(list)}});
            },
    });

    tools_.add({
        .name = "assets_refresh",
        .title = "Refresh assets",
        .description = "Rescans Assets/ after files changed outside the editor and imports new or changed models and textures "
                       "(file_write does this by itself).",
        .handler =
            [this](const ToolArgs&, ToolCall&) {
                requireProject();
                refreshAssets();
                return ToolResult::json({{"assets", assets_.all().size()}});
            },
    });

    tools_.add({
        .name = "files_list",
        .title = "List project files",
        .description = "Files and folders of the game project (Assets/, Scripts/, ProjectSettings/, Packages/, ...). "
                       "Generated folders (Library, Builds, obj, bin, .git) and .meta files are left out.",
        .input = ToolSchema()
                     .string("folder", "Folder relative to the project (default: the project root)")
                     .boolean("recursive", "Include subfolders (default false)")
                     .string("filter", "Only names containing this text (case-insensitive)")
                     .integer("limit", "At most this many (default 500)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const fs::path folder = projectPath(args.string("folder", ""), true);
                const bool recursive = args.boolean("recursive", false);
                const std::string filter = lowerCase(args.string("filter", ""));
                const int64_t limit = std::clamp<int64_t>(args.integer("limit", 500), 1, 10000);
                json list = json::array();
                bool truncated = false;
                std::error_code ec;
                std::function<void(const fs::path&)> walk = [&](const fs::path& at) {
                    std::vector<fs::directory_entry> entries;
                    for (const auto& entry : fs::directory_iterator(at, fs::directory_options::skip_permission_denied, ec)) entries.push_back(entry);
                    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.path() < b.path(); });
                    for (const auto& entry : entries) {
                        const std::string name = pathToUtf8(entry.path().filename());
                        const bool dir = entry.is_directory(ec);
                        if (dir && generatedFolder(name)) continue;
                        if (!dir && entry.path().extension() == ".meta") continue;
                        if (filter.empty() || lowerCase(name).find(filter) != std::string::npos) {
                            if (static_cast<int64_t>(list.size()) >= limit) {
                                truncated = true;
                                return;
                            }
                            json item{{"path", relativePath(entry.path())}};
                            if (dir) item["folder"] = true;
                            else item["bytes"] = entry.file_size(ec);
                            list.push_back(std::move(item));
                        }
                        if (dir && recursive) walk(entry.path());
                        if (truncated) return;
                    }
                };
                walk(folder);
                json out{{"files", std::move(list)}};
                if (truncated) out["truncated"] = true;
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "file_read",
        .title = "Read project file",
        .description = "Reads a text file of the project (C# scripts, scenes, prefabs, materials, settings JSON, shader graphs, "
                       "docs). Long files are read in parts with startLine / maxLines.",
        .input = ToolSchema()
                     .string("path", "Relative to the project, e.g. 'Scripts/Server/SpawnSystem.cs'", true)
                     .integer("startLine", "First line, 1-based (default 1)")
                     .integer("maxLines", "At most this many lines (default 2000)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const fs::path p = projectPath(args.string("path"), true);
                std::error_code ec;
                if (fs::is_directory(p, ec)) throw ToolError("That is a folder: use files_list.");
                if (fs::file_size(p, ec) > 8u * 1024 * 1024) throw ToolError("The file is larger than 8 MB.");
                const std::string text = readFile(p);
                if (text.find('\0') != std::string::npos) throw ToolError("Not a text file (" + std::string(AssetDatabase::typeName(AssetDatabase::typeFromExtension(p))) + ").");
                const int64_t start = std::max<int64_t>(args.integer("startLine", 1), 1);
                const int64_t maxLines = std::clamp<int64_t>(args.integer("maxLines", 2000), 1, 20000);
                std::string out;
                int64_t line = 1, total = 0, last = 0;
                size_t pos = 0;
                while (pos <= text.size()) {
                    size_t end = text.find('\n', pos);
                    if (end == std::string::npos) end = text.size();
                    if (pos == text.size() && end == pos) break;
                    ++total;
                    if (line >= start && line < start + maxLines) {
                        out.append(text, pos, end - pos + (end < text.size() ? 1 : 0));
                        last = line;
                    }
                    ++line;
                    pos = end + 1;
                }
                std::string header = args.string("path") + " (" + std::to_string(total) + " lines";
                if (start > 1 || last < total) header += ", showing " + std::to_string(start) + "-" + std::to_string(last);
                return ToolResult::text(header + "):\n" + out);
            },
    });

    // Where tools may write: inside the project, not in generated folders, settings or .meta files.
    auto writablePath = [this](const std::string& relative) {
        const fs::path p = projectPath(relative, false);
        const fs::path rel = p.lexically_relative(project_.root);
        const std::string first = rel.empty() ? std::string() : pathToUtf8(*rel.begin());
        if (generatedFolder(first)) throw ToolError(first + "/ is generated by the editor: do not write there.");
        if (first == ProjectSettings::kFolder) throw ToolError("Project settings change with project_settings_set (the editor applies them).");
        if (p.extension() == ".meta") throw ToolError(".meta files belong to the editor (they hold asset ids).");
        std::error_code ec;
        if (fs::is_directory(p, ec)) throw ToolError("That is a folder.");
        return p;
    };

    // The project's layout (ProjectLayout.h): a wrong place fails with the right one in the message.
    auto checkLayout = [this](const fs::path& p, const std::string* code) {
        fs::path suggested;
        const std::string problem = layoutProblem(project_, p, code, &suggested);
        if (!problem.empty())
            throw ToolError(problem + (suggested.empty() ? std::string() : " Use '" + relativePath(suggested) + "' instead."));
    };

    // After a tool wrote a file: assets are imported, the open scene reloaded, scripts compiled.
    auto afterWrite = [this](const fs::path& p, json& result) {
        if (inContent(p)) {
            refreshAssets();
            if (const AssetInfo* info = assets_.findByPath(p)) {
                result["assetId"] = AssetDatabase::idToString(info->id);
                assetChanged(info->id);
            }
        }
        if (p == edit_.file()) {
            if (!edit_.dirty() && !play_.running()) scenes_.reload();
            else result["note"] = "This is the open scene, which has unsaved changes: reopen it with scene_open (unsaved = 'discard') to see the file.";
        }
        if (p.extension() == ".cs") result["note"] = "The editor compiles the scripts in a moment. csharp_check shows errors at once; scripts_build waits for the build.";
    };

    auto writeWhole = [](const fs::path& p, const std::string& content, const std::string& shown) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) throw ToolError("Cannot write " + shown);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out) throw ToolError("Writing " + shown + " failed (disk full?)");
    };

    tools_.add({
        .name = "file_write",
        .title = "Write project file",
        .description =
            "Creates or overwrites a text file of the project (whole content). For changes to an existing file use file_edit "
            "(it sends only the changed parts). C# files under Scripts/ are compiled by the editor automatically a moment later; "
            "files under Assets/ get their .meta and are imported. Not for ProjectSettings/ (use project_settings_set) or generated folders. "
            "C# must go into Scripts/Shared|Server|Client|Editor, content (scenes, models, ...) into Assets/: other places are refused.",
        .input = ToolSchema()
                     .string("path", "Relative to the project, e.g. 'Scripts/Shared/Health.cs'", true)
                     .string("content", "The whole new content (UTF-8)", true),
        .destructive = true,
        .handler =
            [this, writablePath, afterWrite, writeWhole, checkLayout](const ToolArgs& args, ToolCall&) {
                const fs::path p = writablePath(args.string("path"));
                std::error_code ec;
                const bool existed = fs::exists(p, ec);
                const std::string content = args.string("content");
                checkLayout(p, &content);  // C# only in the Scripts/ areas, content only in Assets/
                const std::string before = existed ? readFile(p) : std::string();
                writeWhole(p, content, args.string("path"));
                if (existed) recordFileWritten(p, before, content);  // an undo step of the Project window
                else recordFileCreated(p);
                json result{{"path", relativePath(p)}, {"bytes", content.size()}, {"created", !existed}};
                afterWrite(p, result);
                return ToolResult::json(result);
            },
    });

    tools_.add({
        .name = "file_edit",
        .title = "Edit project file",
        .description =
            "Changes parts of an existing text file: every edit replaces the exact text 'old' with 'new'. 'old' must appear "
            "exactly once (add surrounding lines to make it unique) unless 'all' is true. All edits apply in order, or none "
            "when one fails. Line endings (\\n / \\r\\n) are matched to the file. Much cheaper than file_write for small changes.",
        .input = ToolSchema()
                     .string("path", "Relative to the project, e.g. 'Scripts/Server/SpawnSystem.cs'", true)
                     .property("edits",
                               {{"type", "array"},
                                {"description", "Replacements in order: [{\"old\": \"exact text\", \"new\": \"replacement\", \"all\": false}]"},
                                {"minItems", 1},
                                {"items",
                                 {{"type", "object"},
                                  {"properties",
                                   {{"old", {{"type", "string"}, {"description", "Exact text to find (not empty)"}}},
                                    {"new", {{"type", "string"}, {"description", "Replacement (may be empty to delete)"}}},
                                    {"all", {{"type", "boolean"}, {"description", "Replace every occurrence (default false)"}}}}},
                                  {"required", {"old", "new"}}}}},
                               true),
        .destructive = true,
        .handler =
            [this, writablePath, afterWrite, writeWhole](const ToolArgs& args, ToolCall&) {
                const std::string shown = args.string("path");
                const fs::path p = writablePath(shown);
                std::error_code ec;
                if (!fs::exists(p, ec)) throw ToolError("'" + shown + "' does not exist: create it with file_write.");
                std::string text = readFile(p);
                if (text.find('\0') != std::string::npos) throw ToolError("Not a text file.");
                const std::string before = text;
                const bool crlf = text.find("\r\n") != std::string::npos;
                auto toFileEol = [crlf](std::string t) {
                    if (!crlf) return t;
                    std::string out;
                    out.reserve(t.size() + t.size() / 32);
                    for (size_t i = 0; i < t.size(); ++i) {
                        if (t[i] == '\n' && (i == 0 || t[i - 1] != '\r')) out += '\r';
                        out += t[i];
                    }
                    return out;
                };
                const json& edits = args.get("edits");
                if (!edits.is_array() || edits.empty()) throw ToolError("'edits' must be a non-empty array of {\"old\", \"new\"}.");
                size_t replaced = 0;
                int index = 0;
                for (const json& edit : edits) {
                    ++index;
                    const std::string where = "Edit " + std::to_string(index) + ": ";
                    if (!edit.is_object() || !edit.contains("old") || !edit["old"].is_string() || !edit.contains("new") || !edit["new"].is_string())
                        throw ToolError(where + "needs \"old\" and \"new\" strings. Nothing was changed.");
                    const std::string from = toFileEol(edit["old"].get<std::string>());
                    const std::string to = toFileEol(edit["new"].get<std::string>());
                    if (from.empty()) throw ToolError(where + "\"old\" is empty. Nothing was changed.");
                    const bool all = edit.value("all", false);
                    size_t count = 0;
                    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + from.size())) ++count;
                    if (count == 0) {
                        // a hint: the first line of 'old' alone, ignoring indentation
                        std::string firstLine = from.substr(0, from.find_first_of("\r\n"));
                        firstLine.erase(0, firstLine.find_first_not_of(" \t"));
                        std::string hint;
                        if (!firstLine.empty()) {
                            const size_t at = text.find(firstLine);
                            if (at != std::string::npos)
                                hint = " Its first line is at line " + std::to_string(1 + std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n')) +
                                       ": check indentation and the lines after it (file_read).";
                        }
                        throw ToolError(where + "\"old\" was not found in " + shown + "." + hint + " Nothing was changed.");
                    }
                    if (count > 1 && !all)
                        throw ToolError(where + "\"old\" appears " + std::to_string(count) +
                                        " times: add surrounding lines to make it unique, or set \"all\": true. Nothing was changed.");
                    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
                        text.replace(at, from.size(), to);
                        ++replaced;
                        if (!all) break;
                    }
                }
                writeWhole(p, text, shown);
                recordFileWritten(p, before, text);  // an undo step of the Project window
                json result{{"path", relativePath(p)}, {"replacements", replaced}, {"lines", 1 + std::count(text.begin(), text.end(), '\n')}};
                afterWrite(p, result);
                return ToolResult::json(result);
            },
    });

    tools_.add({
        .name = "files_search",
        .title = "Search in project files",
        .description =
            "Finds text in the project's text files (scripts, scenes, prefabs, materials, settings, docs) and returns matching "
            "lines as 'path:line: text'. Use it to find where something is used before reading whole files. Generated folders "
            "and binary files are skipped. For C# symbols (declarations, references) csharp_find is more exact.",
        .input = ToolSchema()
                     .string("query", "Text to find (case-insensitive unless caseSensitive), or a regular expression with regex = true", true)
                     .boolean("regex", "'query' is an ECMAScript regular expression (default false)")
                     .boolean("caseSensitive", "Match case (default false)")
                     .string("folder", "Only in this folder, relative to the project (default: whole project)")
                     .string("extension", "Only files with this extension, e.g. '.cs' or '.prefab'")
                     .integer("context", "Lines of context before and after each match (default 0, at most 5)")
                     .integer("limit", "At most this many matches (default 100)"),
        .thread = ToolThread::Worker,
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const fs::path folder = projectPath(args.string("folder", ""), true);
                const fs::path root = project_.root;
                const std::string query = args.string("query");
                if (query.empty()) throw ToolError("'query' is empty.");
                const bool caseSensitive = args.boolean("caseSensitive", false);
                const bool useRegex = args.boolean("regex", false);
                std::string extension = lowerCase(args.string("extension", ""));
                if (!extension.empty() && extension[0] != '.') extension.insert(extension.begin(), '.');
                const int context = static_cast<int>(std::clamp<int64_t>(args.integer("context", 0), 0, 5));
                const auto limit = static_cast<size_t>(std::clamp<int64_t>(args.integer("limit", 100), 1, 2000));
                std::regex re;
                if (useRegex) {
                    try {
                        re = std::regex(query, caseSensitive ? std::regex::ECMAScript : std::regex::ECMAScript | std::regex::icase);
                    } catch (const std::regex_error& e) {
                        throw ToolError(std::string("Invalid regular expression: ") + e.what());
                    }
                }
                const std::string needle = caseSensitive ? query : lowerCase(query);
                auto matches = [&](const std::string& line) {
                    if (useRegex) return std::regex_search(line, re);
                    return (caseSensitive ? line : lowerCase(line)).find(needle) != std::string::npos;
                };
                auto rel = [&root](const fs::path& f) {
                    std::string r = pathToUtf8(f.lexically_normal().lexically_relative(root.lexically_normal()));
                    std::replace(r.begin(), r.end(), '\\', '/');
                    return r;
                };

                std::string out;
                size_t found = 0, files = 0;
                bool truncated = false;
                std::error_code ec;
                std::vector<fs::path> list;
                for (auto it = fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
                     !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                    const std::string name = pathToUtf8(it->path().filename());
                    if (it->is_directory(ec)) {
                        if (generatedFolder(name)) it.disable_recursion_pending();
                        continue;
                    }
                    const std::string ext = lowerCase(pathToUtf8(it->path().extension()));
                    if (ext == ".meta" || (!extension.empty() && ext != extension)) continue;
                    if (it->file_size(ec) > 2u * 1024 * 1024) continue;
                    list.push_back(it->path());
                }
                std::sort(list.begin(), list.end());
                for (const fs::path& file : list) {
                    const std::string text = readFile(file);
                    if (text.find('\0') != std::string::npos) continue;  // binary
                    std::vector<std::string> lines;
                    for (size_t pos = 0; pos <= text.size();) {
                        size_t end = text.find('\n', pos);
                        if (end == std::string::npos) end = text.size();
                        std::string line = text.substr(pos, end - pos);
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        lines.push_back(std::move(line));
                        pos = end + 1;
                    }
                    bool inFile = false;
                    int shownUpTo = -1;
                    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
                        if (!matches(lines[static_cast<size_t>(i)])) continue;
                        if (found >= limit) {
                            truncated = true;
                            break;
                        }
                        ++found;
                        if (!inFile) {
                            inFile = true;
                            ++files;
                        }
                        const std::string path = rel(file);
                        const int from = std::max(i - context, shownUpTo + 1);
                        const int to = std::min(i + context, static_cast<int>(lines.size()) - 1);
                        if (context > 0 && shownUpTo >= 0 && from > shownUpTo + 1) out += "--\n";
                        for (int k = from; k <= to; ++k) {
                            std::string line = lines[static_cast<size_t>(k)];
                            if (line.size() > 240) line = line.substr(0, 240) + "...";
                            out += path + (k == i ? ":" : "-") + std::to_string(k + 1) + ": " + line + "\n";
                        }
                        shownUpTo = to;
                    }
                    if (truncated) break;
                }
                if (found == 0) return ToolResult::text("No matches for '" + query + "'.");
                std::string header = std::to_string(found) + " match(es) in " + std::to_string(files) + " file(s)";
                if (truncated) header += ", stopped at the limit (narrow the search with folder / extension)";
                return ToolResult::text(header + ":\n" + out);
            },
    });

    tools_.add({
        .name = "file_delete",
        .title = "Delete project file",
        .description = "Deletes a file or folder of the project (with its .meta file): an undo step of the Project window (Ctrl+Z there brings "
                       "it back); it waits in the project's trash and goes to the recycle bin when the project closes.",
        .input = ToolSchema().string("path", "Relative to the project", true),
        .destructive = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const fs::path p = projectPath(args.string("path"), true);
                const fs::path rel = p.lexically_relative(project_.root);
                if (p == project_.root || rel == "Assets" || rel == "Scripts" || rel == ProjectSettings::kFolder || rel == "Packages" ||
                    p == project_.file() || p == project_.solution())
                    throw ToolError("That is a part of the project itself and cannot be deleted.");
                if (play_.running() && p == edit_.file()) throw ToolError("Stop play mode first (play_stop).");
                deletePath(p);
                std::error_code ec;
                if (fs::exists(p, ec)) throw ToolError("The file could not be deleted (see console_read).");
                return ToolResult::text("Deleted (undo in the Project window brings it back): " + args.string("path"));
            },
    });

    tools_.add({
        .name = "file_move",
        .title = "Move / rename project file",
        .description = "Moves or renames a file or folder. Under Assets/ the asset ids stay the same (references keep working); "
                       "renaming a .cs file also renames the class in it.",
        .input = ToolSchema()
                     .string("path", "File or folder to move, relative to the project", true)
                     .string("to", "New path (or an existing folder to move it into)", true),
        .destructive = true,
        .handler =
            [this, checkLayout](const ToolArgs& args, ToolCall&) {
                const fs::path from = projectPath(args.string("path"), true);
                fs::path to = projectPath(args.string("to"), false);
                std::error_code ec;
                if (fs::is_directory(to, ec)) to /= from.filename();
                if (to == from) return ToolResult::text("Nothing to do.");
                if (fs::exists(to, ec)) throw ToolError("'" + args.string("to") + "' already exists.");
                if (!fs::is_directory(from, ec)) {
                    const std::string code = from.extension() == ".cs" ? readFile(from) : std::string();
                    checkLayout(to, from.extension() == ".cs" ? &code : nullptr);
                }
                if (inContent(from) != (inContent(to) || to.parent_path() == project_.assetsDir() || to.parent_path() == project_.audioDir()))
                    throw ToolError("Files move within Assets/ and Audio/ or outside them, not between the two (asset ids live in Assets/ and Audio/).");
                fs::create_directories(to.parent_path(), ec);
                fs::path at = from;
                if (to.parent_path() != from.parent_path()) {
                    if (!movePath(from, to.parent_path())) throw ToolError("The move failed (see console_read).");
                    at = to.parent_path() / from.filename();
                }
                if (at.filename() != to.filename()) {
                    const bool dir = fs::is_directory(at, ec);
                    if (!dir && to.extension() != at.extension()) throw ToolError("Renaming keeps the extension (" + pathToUtf8(at.extension()) + ").");
                    if (!renamePath(at, pathToUtf8(dir ? to.filename() : to.stem()))) throw ToolError("The rename failed (see console_read).");
                }
                return ToolResult::json({{"path", relativePath(to)}});
            },
    });
}

}  // namespace me::editor

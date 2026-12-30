// The shader graph package's tools for AI assistants (MCP): the node library (what a
// .shadergraph file may contain), creating and compiling graphs, and creating materials.
//
// Graphs are JSON files: an AI creates one with shadergraph_create, reads it with file_read,
// edits nodes and connections with file_write and checks it with shadergraph_compile.
#include "ShaderGraphTools.h"

#include <algorithm>
#include <cctype>

#include <nlohmann/json.hpp>

#include "Compiler.h"
#include "Graph.h"
#include "LayeredLit.h"
#include "NodeLibrary.h"
#include "TextureImporter.h"
#include "me/assets/Material.h"
#include "me/editor/EditorContext.h"
#include "me/editor/Platform.h"
#include "me/editor/StandardLit.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;
using namespace me::shadergraph;

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

json portJson(const PortDef& p, bool input) {
    json j{{"name", p.name}, {"type", typeLabel(p.type)}};
    if (input) {
        if (p.binding != Binding::None) j["defaultsTo"] = "a vertex / pixel value when unconnected";
        else if (p.type != PortType::Texture2D) j["default"] = p.value;
    }
    return j;
}

// A project file path (relative or absolute) inside the project, or ToolError.
fs::path projectFile(EditorContext& ctx, const std::string& text) {
    fs::path p = pathFromUtf8(text);
    if (p.is_relative()) p = ctx.project().root / p;
    p = p.lexically_normal();
    const auto rel = p.lexically_relative(ctx.project().assetsDir());
    if (rel.empty() || *rel.begin() == "..") throw ToolError("'" + text + "' must be under Assets/.");
    return p;
}

std::string relativeTo(EditorContext& ctx, const fs::path& file) {
    std::string s = pathToUtf8(file.lexically_relative(ctx.project().root));
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

const std::vector<std::string> kSurfaceTypeChoices = {"standard", "skin", "leaves", "clearCoat", "cloth", "glass"};

SurfaceType surfaceTypeArg(const std::string& text) {
    for (int i = 0; i < kSurfaceTypeCount; ++i)
        if (text == surfaceTypeId(static_cast<SurfaceType>(i))) return static_cast<SurfaceType>(i);
    throw ToolError("'" + text + "' is not a material type: standard, skin, leaves, clearCoat, cloth or glass.");
}

AssetId assetOf(EditorContext& ctx, const std::string& text) {
    if (text.size() == 16) {
        const AssetId id = AssetDatabase::idFromString(text);
        if (id && ctx.assets().find(id)) return id;
    }
    const AssetInfo* info = ctx.assets().findByPath(projectFile(ctx, text));
    if (!info) throw ToolError("'" + text + "' is not an asset of the project.");
    return info->id;
}

}  // namespace

void registerShaderGraphTools(ToolRegistry& tools, EditorContext& ctx, std::function<void()> rescanNodes) {
    tools.add({
        .name = "shadergraph_nodes",
        .title = "Shader graph nodes",
        .description =
            "The nodes a .shadergraph may use (math, UV, procedural noise, textures, engine inputs such as "
            "the sun direction or camera matrices, the project's custom .slang nodes): id (the node's 'type' in the file), "
            "category, description and, with details, the input / output ports and options.",
        .input = ToolSchema()
                     .string("filter", "Only nodes whose id, name or category contains this (case-insensitive)")
                     .boolean("details", "Include ports and options (default: true when 30 or fewer nodes match)"),
        .readOnly = true,
        .handler =
            [rescanNodes](const ToolArgs& args, ToolCall&) {
                rescanNodes();
                const std::string f = lower(args.string("filter", ""));
                std::vector<const NodeDef*> defs;
                for (const NodeDef& d : NodeLibrary::instance().all()) {
                    if (d.hidden) continue;
                    if (!f.empty() && lower(d.id + " " + d.name + " " + d.category).find(f) == std::string::npos) continue;
                    defs.push_back(&d);
                }
                const bool details = args.boolean("details", defs.size() <= 30);
                json list = json::array();
                for (const NodeDef* d : defs) {
                    json n{{"id", d->id}, {"name", d->name}, {"category", d->category}};
                    if (!d->description.empty()) n["description"] = d->description;
                    if (details) {
                        Node probe;
                        probe.type = d->id;
                        std::vector<PortDef> ins, outs;
                        NodeLibrary::instance().portsOf(probe, ins, outs);
                        json ji = json::array(), jo = json::array();
                        for (const PortDef& p : ins) ji.push_back(portJson(p, true));
                        for (const PortDef& p : outs) jo.push_back(portJson(p, false));
                        n["inputs"] = std::move(ji);
                        n["outputs"] = std::move(jo);
                        if (!d->options.empty()) {
                            json opts = json::array();
                            for (const OptionDef& o : d->options) {
                                json jo2{{"name", o.name}};
                                if (!o.choices.empty()) jo2["choices"] = o.choices;
                                opts.push_back(std::move(jo2));
                            }
                            n["options"] = std::move(opts);
                        }
                        if (d->stage == StageRule::FragmentOnly) n["stage"] = "fragment only";
                        if (d->stage == StageRule::VertexOnly) n["stage"] = "vertex only";
                    }
                    list.push_back(std::move(n));
                }
                json out{{"nodes", std::move(list)}};
                if (f.empty() || std::string("engine input").find(f) != std::string::npos) {
                    json inputs = json::array();
                    for (const EngineInput& e : engineInputs())
                        inputs.push_back({{"id", e.id}, {"type", typeLabel(e.type)}, {"description", e.description}});
                    out["engineInputs"] = std::move(inputs);
                    out["engineInputsNote"] = "Use them with an 'engine' node whose texts.Input is the id.";
                }
                return ToolResult::json(out);
            },
    });

    tools.add({
        .name = "shadergraph_create",
        .title = "Create shader graph",
        .description = "Creates a .shadergraph with the default nodes of a material model (lit, unlit or a full-screen effect) "
                       "and returns its JSON: 'graph' is the whole file (links, nodes, properties, settings at the top level) for editing "
                       "it with file_write.",
        .input = ToolSchema()
                     .string("path", "New file under Assets/, e.g. 'Assets/Shaders/Water.shadergraph'", true)
                     .choice("model", "Material model (default lit)", {"lit", "unlit", "fullscreen"})
                     .choice("type", "What a lit surface is made of (default standard); each type adds inputs to the Fragment node, listed in the answer", kSurfaceTypeChoices),
        .handler =
            [&ctx](const ToolArgs& args, ToolCall&) {
                fs::path file = projectFile(ctx, args.string("path"));
                if (file.extension() != ".shadergraph") file += ".shadergraph";
                std::error_code ec;
                if (fs::exists(file, ec)) throw ToolError("The file already exists.");
                fs::create_directories(file.parent_path(), ec);
                const std::string model = args.string("model", "lit");
                Graph graph = makeDefaultGraph(model == "unlit" ? MaterialModel::Unlit : model == "fullscreen" ? MaterialModel::FullScreen : MaterialModel::Lit);
                if (args.has("type")) {
                    if (graph.settings.model != MaterialModel::Lit) throw ToolError("Only lit graphs have a type.");
                    graph.settings.surface = surfaceTypeArg(args.string("type"));
                }
                std::string error;
                if (!saveGraph(file, graph, &error)) throw ToolError(error);
                ctx.refreshAssets();
                json answer{{"path", relativeTo(ctx, file)}, {"graph", toJson(graph)}};
                if (const Node* fragment = graph.find(graph.master(false)); fragment && graph.settings.surfaceType() != SurfaceType::Standard) {
                    std::vector<PortDef> ins, outs;
                    NodeLibrary::instance().portsOf(*fragment, ins, outs);
                    json inputs = json::array();
                    for (size_t i = 0; i < std::size(kSurfaceInputs); ++i)
                        if (kSurfaceInputs[i].type == graph.settings.surfaceType()) {
                            json input = portJson(ins[kFirstSurfaceInput + i], true);
                            input["input"] = kFirstSurfaceInput + i;
                            inputs.push_back(std::move(input));
                        }
                    answer["typeInputs"] = std::move(inputs);  // (their numbers in links to the Fragment node)
                }
                return ToolResult::json(answer);
            },
    });

    tools.add({
        .name = "shadergraph_compile",
        .title = "Compile shader graph",
        .description = "Compiles a .shadergraph (code generation + slangc) as the editor does on import and returns the errors "
                       "by node id. Materials using it update in the scene view.",
        .input = ToolSchema().string("path", "The .shadergraph under Assets/", true),
        .timeoutSeconds = 120,
        .handler =
            [&ctx, rescanNodes](const ToolArgs& args, ToolCall&) {
                rescanNodes();
                const AssetId id = assetOf(ctx, args.string("path"));
                const AssetInfo* info = ctx.assets().find(id);
                if (!info || info->type != AssetType::ShaderGraph) throw ToolError("Not a .shadergraph asset.");
                std::vector<CodeGenError> errors;
                const bool ok = importGraph(ctx.assets(), *info, &errors);
                ctx.renderer().invalidateAsset(id);
                json list = json::array();
                for (const CodeGenError& e : errors) {
                    json j{{"message", e.message}};
                    if (e.node != kNoNode) j["node"] = e.node;
                    list.push_back(std::move(j));
                }
                ToolResult r = ToolResult::json({{"ok", ok}, {"errors", std::move(list)}});
                r.isError = !ok;
                return r;
            },
    });

    tools.add({
        .name = "material_create",
        .title = "Create material",
        .description =
            "Creates a .mat material: a shader (a .shadergraph, or the engine's Standard Lit graph) with property values "
            "(colors / vectors as [r, g, b, a], sRGB for colors) and textures by property reference. Standard Lit has _BaseMap, "
            "_BaseColor, _NormalMap (green up), _NormalStrength, _OrmMap (occlusion in red, roughness in green, metallic in blue; "
            "texture_pack_orm makes one from separate maps), _Metallic, _Smoothness, _OcclusionStrength, _EmissionMap and "
            "_EmissionColor (linear, may exceed 1). The numbers multiply the maps; with a map and no number of yours the map shows as it is. "
            "Shader 'Layered Lit' (created when missing) blends a base and four layers by the mesh's weights (MeshData.Layers in C#, or vertex "
            "colors), for ground and roads: _BaseMap, _BaseColor, _NormalMap, _NormalStrength, _OrmMap (height in alpha), _Smoothness, _Size "
            "(meters per repeat), _HeightOffset, _ThreeSides (cliffs), _MeshUv, the same with 1 to 4 after the name for the layers, and "
            "_HeightBlend, _FarTiling, _FarDistance for all. "
            "Shader 'Standard Relief' (created when missing) is Standard Lit with real depth from a height map (parallax occlusion mapping): _HeightMap "
            "(red: white lies on the mesh, black _ReliefDepth meters below it), _ReliefDepth, _Silhouettes (0: no outline at curved edges, cheaper), _CutEdges and "
            "_Edges (min u, min v, max u, max v of the mesh: the relief also ends there, for walls), _ReliefShadows. "
            "Put it on an entity through the Model component's 'material' field (scene_update_entity). 'type' picks a sibling of Standard Lit with the same "
            "properties and more: skin (_Subsurface, _SubsurfaceColor, _Thickness: 0 thin like an ear, 1 solid), leaves (_Translucency, "
            "_TranslucencyColor, _Cutoff; two-sided), clearCoat (_Coat, _CoatSmoothness), cloth (_SheenColor, _SheenRoughness), glass "
            "(_Transmission, _Ior, _GlassThickness in meters, _AbsorptionColor, _AbsorptionDistance; _BaseColor tints it, _Smoothness below 1 frosts it).",
        .input = ToolSchema()
                     .string("path", "New file under Assets/, e.g. 'Assets/Materials/Red.mat'", true)
                     .string("shader", "A .shadergraph path or asset id, or 'Layered Lit' or 'Standard Relief' (default: Assets/Shaders/Standard Lit.shadergraph, the engine's lit shader, created when missing)")
                     .choice("type", "Instead of a shader: what it is made of (default standard)", kSurfaceTypeChoices)
                     .object("values", "Property reference -> [x, y, z, w], e.g. {\"_BaseColor\": [1, 0, 0, 1]}")
                     .object("textures", "Property reference -> texture path or asset id"),
        .handler =
            [&ctx](const ToolArgs& args, ToolCall&) {
                fs::path file = projectFile(ctx, args.string("path"));
                if (file.extension() != ".mat") file += ".mat";
                std::error_code ec;
                fs::create_directories(file.parent_path(), ec);
                MaterialFile m;
                std::string error;
                const std::string shader = args.string("shader", "");  // empty = not given
                if (!shader.empty() && args.has("type")) throw ToolError("Give shader or type, not both.");
                if (args.has("type")) {
                    const SurfaceType type = surfaceTypeArg(args.string("type"));
                    if (!ensureSurfaceGraph(ctx.assets(), type, &error)) throw ToolError(error);
                    m.shader = surfaceGraphId(ctx.assets(), type);
                } else if (shader == kLayeredLitName) {
                    if (!ensureLayeredLit(ctx.assets(), &error)) throw ToolError(error);
                    m.shader = layeredLitId(ctx.assets());
                } else if (shader == kStandardReliefName) {
                    if (!ensureReliefGraph(ctx.assets(), &error)) throw ToolError(error);
                    m.shader = kStandardReliefId;
                } else if (!shader.empty()) {
                    m.shader = assetOf(ctx, shader);
                } else {
                    if (!ensureStandardLit(ctx.assets(), &error)) throw ToolError(error);
                    m.shader = kStandardLitId;
                }
                if (const json& values = args.get("values"); values.is_object())
                    for (const auto& [ref, v] : values.items()) {
                        std::array<float, 4> a{0, 0, 0, 1};
                        if (v.is_number()) a[0] = v.get<float>();
                        else if (v.is_array())
                            for (size_t i = 0; i < 4 && i < v.size(); ++i) a[i] = v[i].get<float>();
                        else throw ToolError("values." + ref + " must be a number or [x, y, z, w]");
                        m.values[ref] = a;
                    }
                if (const json& textures = args.get("textures"); textures.is_object())
                    for (const auto& [ref, v] : textures.items()) m.textures[ref] = assetOf(ctx, v.get<std::string>());
                if (surfaceTypeOfGraph(ctx.assets(), m.shader)) setValuesForMaps(m);
                if (!writeMaterialFile(file, m, &error)) throw ToolError(error);
                ctx.refreshAssets();
                const AssetInfo* info = ctx.assets().findByPath(file);
                if (info) ctx.renderer().invalidateAsset(info->id);
                return ToolResult::json({{"path", relativeTo(ctx, file)},
                                         {"assetId", info ? AssetDatabase::idToString(info->id) : std::string()}});
            },
    });

    tools.add({
        .name = "texture_pack_orm",
        .title = "Pack an ORM map",
        .description =
            "Packs separate grey textures into the one ORM map a Standard Lit material reads as _OrmMap: occlusion in red, roughness "
            "in green, metallic in blue, and in alpha the height that Layered Lit blends layers by. Leave out the ones there are none of (they count as white). Models imported from files get "
            "theirs by themselves.",
        .input = ToolSchema()
                     .string("path", "New PNG under Assets/, e.g. 'Assets/Textures/Crate_ORM.png'", true)
                     .string("occlusion", "Texture path or asset id")
                     .string("roughness", "Texture path or asset id")
                     .string("smoothness", "Instead of roughness: a smoothness (gloss) texture")
                     .string("metallic", "Texture path or asset id")
                     .string("height", "Texture path or asset id: white stands out where layers of textures meet"),
        .handler =
            [&ctx](const ToolArgs& args, ToolCall&) {
                fs::path file = projectFile(ctx, args.string("path"));
                if (lower(pathToUtf8(file.extension())) != ".png") file += ".png";
                const auto source = [&](const char* name) {
                    OrmSource s;
                    if (args.has(name)) s.file = ctx.assets().find(assetOf(ctx, args.string(name)))->path;
                    return s;
                };
                if (args.has("roughness") && args.has("smoothness")) throw ToolError("Give roughness or smoothness, not both.");
                OrmSources sources{source("occlusion"), source(args.has("smoothness") ? "smoothness" : "roughness"), source("metallic"), source("height")};
                sources.roughness.invert = args.has("smoothness");
                if (sources.occlusion.empty() && sources.roughness.empty() && sources.metallic.empty() && sources.height.empty()) throw ToolError("Give at least one texture.");
                std::error_code ec;
                fs::create_directories(file.parent_path(), ec);
                std::string error;
                const AssetId id = createOrmMap(ctx.assets(), sources, file, &error);
                if (!id) throw ToolError(error);
                ctx.refreshAssets();
                return ToolResult::json({{"path", relativeTo(ctx, file)}, {"assetId", AssetDatabase::idToString(id)}});
            },
    });
}

}  // namespace me::editor

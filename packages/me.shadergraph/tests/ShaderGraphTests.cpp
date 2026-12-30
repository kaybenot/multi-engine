// Shader graph tests: every node of the library is generated into a graph (fragment and vertex
// stage) and compiled with slangc, plus property types, settings, previews, custom functions and
// node libraries, subgraphs. Usage: shadergraph_tests <slangc> <shader lib dir> <work dir> [--each]
//   --each   compile every node in its own graph (slower; shows exactly which node fails)
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "CodeGen.h"
#include "CustomNodes.h"
#include "Graph.h"
#include "LayeredLit.h"
#include "NodeLibrary.h"
#include "Subgraph.h"
#include "SurfaceGraphs.h"

using namespace me;
using namespace me::shadergraph;
namespace fs = std::filesystem;

namespace {

std::string g_slangc, g_lib;
fs::path g_work;
int g_failures = 0;

std::string quote(const std::string& s) { return "\"" + s + "\""; }

// Sampled textures a WGSL shader names: a browser gives a fragment shader 16, the renderer's and the material's together.
int texturesIn(const fs::path& wgsl) {
    std::ifstream in(wgsl);
    int count = 0;
    for (std::string line; std::getline(in, line);)
        if (line.find("@binding(") != std::string::npos && line.find(": texture_") != std::string::npos && line.find(": texture_storage") == std::string::npos) ++count;
    return count;
}

bool compile(const std::string& name, const std::string& source, int textures = 0) {
    const fs::path src = g_work / (name + ".slang");
    {
        std::ofstream out(src);
        out << source;
    }
    // vsMain, psMain and psShadow (the shadow map stage of alpha-clipped graphs; it exists in every
    // graph, so every node is checked in it too), for both tiers: Full and Compat (SPIR-V 1.3 with
    // ME_TIER_COMPAT=1, whose version is checked: a Vulkan 1.1 device loads nothing newer). Lit opaque
    // graphs also psGBuffer (the G-buffer stage of deferred lighting, shaders/lib/me_gbuffer.slang).
    const bool gbuffer = source.find("#define ME_UNLIT 0") != std::string::npos && source.find("#define ME_TRANSPARENT 0") != std::string::npos &&
                         source.find("#define ME_FULLSCREEN 1") == std::string::npos;
    // Graphs with textures also the variant that reads them from the renderer's table (3).
    const int variants = source.find("ME_TEXTURE_TABLE") != std::string::npos ? 4 : 3;
    for (int compat = 0; compat < variants; ++compat)  // 2: WebGPU (WGSL)
    for (const char* entryName : {"vsMain", "psMain", "psShadow", "psGBuffer"}) {
        const std::string entry = entryName;
        if (entry == "psGBuffer" && !gbuffer) continue;
        const char* stage = entry == "vsMain" ? "vertex" : "fragment";
        const std::string suffix = compat == 3 ? ".table" : compat == 2 ? ".webgpu" : compat ? ".compat" : "";
        const fs::path spv = g_work / (name + "." + entry + suffix + (compat == 2 ? ".wgsl" : ".spv"));
        const fs::path log = g_work / (name + "." + entry + suffix + ".log");
        std::string cmd = quote(g_slangc) + " " + quote(src.string()) + " -I " + quote(g_lib) + (compat == 2 ? " -target wgsl" : " -target spirv") +
                          (compat == 3   ? " -D ME_TEXTURE_TABLE=1"
                           : compat == 2 ? " -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1 -D ME_MATERIAL_TEXTURES=" + std::to_string(textures)
                           : compat      ? " -profile spirv_1_3 -D ME_TIER_COMPAT=1" : "") + " -fvk-use-entrypoint-name -entry " + entry +
                          " -stage " + stage + " -o " + quote(spv.string()) + " > " + quote(log.string()) + " 2>&1";
#ifdef _WIN32
        cmd = "\"" + cmd + "\"";  // cmd.exe /c strips the outer quotes
#endif
        if (std::system(cmd.c_str()) != 0) {
            std::ifstream in(log);
            std::stringstream text;
            text << in.rdbuf();
            std::cerr << "FAIL " << name << " (" << stage << suffix << "):\n" << text.str() << "\n";
            return false;
        }
        if (compat == 2 && textures <= 6 && texturesIn(spv) > 16) {  // (the renderer's give way down to 10: me_tier.slang)
            std::cerr << "FAIL " << name << " (" << stage << ", WebGPU): " << texturesIn(spv) << " textures, a browser gives 16\n";
            return false;
        }
        if (compat == 1) {
            std::ifstream in(spv, std::ios::binary);
            uint32_t header[2] = {};
            in.read(reinterpret_cast<char*>(header), sizeof header);
            if (header[1] > 0x00010300u) {
                std::cerr << "FAIL " << name << " (" << stage << ", Compat): SPIR-V " << (header[1] >> 16) << "." << ((header[1] >> 8) & 0xFF)
                          << ", the Compat tier needs 1.3\n";
                return false;
            }
        }
    }
    return true;
}

// Connects output `port` of `node` to a vector input of `target` (through helper nodes for
// textures and matrices).
void connectToVector(Graph& g, NodeId node, int port, PortType type, NodeId target, int input) {
    if (type == PortType::Texture2D) {
        NodeId sample = g.add("texture.sample", 0, 0);
        g.connect(node, port, sample, 0);
        g.connect(sample, 0, target, input);
    } else if (isMatrix(type) || type == PortType::DynamicMatrix) {
        NodeId split = g.add("math.matrixsplit", 0, 0);
        g.connect(node, port, split, 0);
        g.connect(split, 0, target, input);
    } else {
        g.connect(node, port, target, input);
    }
}

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

bool generateAndCompile(const Graph& g, const std::string& name, NodeId preview = kNoNode, bool live = false) {
    CodeGenOptions o;
    o.name = name;
    o.previewNode = preview;
    o.liveConstants = live;
    CodeGenResult r = generate(g, o);
    if (!r.ok()) {
        for (const CodeGenError& e : r.errors) std::cerr << "FAIL " << name << ": node " << e.node << ": " << e.message << "\n";
        return false;
    }
    return compile(name, r.source, r.shader.textureCount);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: shadergraph_tests <slangc> <shader lib dir> <work dir> [--each]\n";
        return 2;
    }
    g_slangc = argv[1];
    g_lib = argv[2];
    g_work = fs::absolute(argv[3]);  // includes in generated code must not depend on the working directory
    const bool each = argc > 4 && std::string(argv[4]) == "--each";
    fs::create_directories(g_work);
    NodeLibrary& lib = NodeLibrary::instance();

    // --- node libraries (@node functions in .slang files)
    {
        const std::string text =
            "#include \"me_nodes.slang\"\n"
            "// Functions marked \"@node Category/Name\" are nodes.\n"
            "// @node Effects/Dissolve: Burns the surface away.\n"
            "float4 Dissolve(float4 Color, float Noise, float Amount /*= 0.5*/, out float Mask)\n"
            "{\n    Mask = step(Amount, Noise);\n    return Color * Mask;\n}\n"
            "// @node Sampling/Tint Texture\n"
            "void TintTexture(Sampler2D Tex, float2 UV, float3 Tint /*= float3(1, 0.5, 0.25)*/, out float3 Out)\n"
            "{\n    Out = Tex.Sample(UV).rgb * Tint;\n}\n";
        const fs::path file = g_work / "custom_nodes.slang";
        std::ofstream(file) << text;
        std::vector<std::string> problems;
        std::vector<NodeDef> defs = parseNodeLibrary(text, file.generic_string(), "custom.test.", &problems);
        for (const std::string& p : problems) std::cerr << "problem: " << p << "\n";
        check(defs.size() == 2, "node library: two @node functions");
        check(problems.empty(), "node library: a comment about @node is no marker");
        if (defs.size() == 2) {
            check(defs[0].inputs.size() == 3 && defs[0].outputs.size() == 2 && defs[0].category == "Custom/Effects", "Dissolve ports");
            check(defs[0].inputs[2].value[0] == 0.5f, "Dissolve default value");
            check(defs[1].inputs[0].type == PortType::Texture2D, "TintTexture texture input");
        }
        lib.setProjectNodes(std::move(defs));
    }

    // --- every node, fragment and vertex stage
    int nodes = 0;
    Graph allFragment = makeDefaultGraph(MaterialModel::Unlit), allVertex = makeDefaultGraph(MaterialModel::Unlit);
    NodeId sumF = kNoNode, sumV = kNoNode;
    for (const NodeDef& def : lib.all()) {
        if (def.hidden) continue;
        ++nodes;
        for (int vertex = 0; vertex < 2; ++vertex) {
            if ((def.stage == StageRule::FragmentOnly && vertex) || (def.stage == StageRule::VertexOnly && !vertex)) continue;
            Graph& all = vertex ? allVertex : allFragment;
            NodeId& sum = vertex ? sumV : sumF;
            NodeId n = all.add(def.id, 0, 0);
            std::vector<PortDef> ins, outs;
            lib.portsOf(*all.find(n), ins, outs, &all);
            if (outs.empty()) continue;
            // chain: sum = Add(previous sum, this node)
            NodeId add = all.add("math.add", 0, 0);
            if (sum) all.connect(sum, 0, add, 0);
            connectToVector(all, n, 0, outs[0].type, add, 1);
            sum = add;
            if (each) {
                Graph g = makeDefaultGraph(MaterialModel::Lit);
                NodeId single = g.add(def.id, 0, 0);
                connectToVector(g, single, 0, outs[0].type, vertex ? g.master(true) : g.master(false), 0);
                check(generateAndCompile(g, "node_" + def.id + (vertex ? "_vs" : "_fs")), def.id + (vertex ? " (vertex)" : " (fragment)"));
            }
        }
    }
    allFragment.connect(sumF, 0, allFragment.master(false), 0);
    allVertex.connect(sumV, 0, allVertex.master(true), 0);
    check(generateAndCompile(allFragment, "all_nodes_fragment"), "all nodes in the fragment stage");
    check(generateAndCompile(allVertex, "all_nodes_vertex"), "all nodes in the vertex stage");
    // editor previews: inline values as material values (live editing)
    check(generateAndCompile(allFragment, "all_nodes_fragment_live", kNoNode, true), "all nodes, live constants (fragment)");
    check(generateAndCompile(allVertex, "all_nodes_vertex_live", kNoNode, true), "all nodes, live constants (vertex)");
    {
        CodeGenOptions o;
        o.liveConstants = true;
        CodeGenResult r = generate(allFragment, o);
        const MaterialFile values = livePreviewValues(allFragment, r.shader);
        size_t live = 0;
        for (const ShaderProperty& p : r.shader.properties) {
            NodeId n;
            int input;
            if (parseLiveReference(p.reference, n, input)) ++live, check(values.values.count(p.reference) == 1, "live value of " + p.reference);
        }
        check(live > 0 && r.shader.properties.size() * 16 <= kMaxMaterialBytes, "live constants fit the material block");
    }

    // --- every engine input (the list under the blackboard), both stages
    for (int vertex = 0; vertex < 2; ++vertex) {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        NodeId sum = kNoNode;
        for (const EngineInput& e : engineInputs()) {
            NodeId n = g.add("engine", 0, 0);
            g.find(n)->texts["Input"] = e.id;
            NodeId add = g.add("math.add", 0, 0);
            if (sum) g.connect(sum, 0, add, 0);
            connectToVector(g, n, 0, e.type, add, 1);
            sum = add;
        }
        g.connect(sum, 0, g.master(vertex != 0), 0);
        check(generateAndCompile(g, vertex ? "engine_inputs_vs" : "engine_inputs_fs"), std::string("engine inputs") + (vertex ? " (vertex)" : " (fragment)"));
    }

    // --- properties of every type, settings combinations, normal spaces, previews
    {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        const ShaderPropertyType types[] = {ShaderPropertyType::Float, ShaderPropertyType::Vector2, ShaderPropertyType::Vector3,
                                            ShaderPropertyType::Vector4, ShaderPropertyType::Color,   ShaderPropertyType::Int,
                                            ShaderPropertyType::Bool,    ShaderPropertyType::Texture2D};
        NodeId sum = kNoNode;
        for (ShaderPropertyType t : types) {
            Property p;
            p.id = g.newPropertyId();
            p.name = std::string("Prop ") + propertyTypeName(t);
            p.reference = g.uniqueReference(referenceFromName(p.name));
            p.type = t;
            g.properties.push_back(p);
            NodeId n = g.add("property", 0, 0);
            g.find(n)->texts["Property"] = p.id;
            std::vector<PortDef> ins, outs;
            lib.portsOf(*g.find(n), ins, outs, &g);
            NodeId add = g.add("math.add", 0, 0);
            if (sum) g.connect(sum, 0, add, 0);
            connectToVector(g, n, 0, outs[0].type, add, 1);
            sum = add;
        }
        g.connect(sum, 0, g.master(false), 0);
        NodeId normalTex = g.add("texture.sample", 0, 0);
        g.find(normalTex)->choices["Type"] = 1;
        g.connect(normalTex, 5, g.master(false), 1);
        CodeGenResult r = generate(g, {"properties"});
        check(r.ok() && r.shader.textureCount == 2 && r.shader.properties.size() == 11 &&
                  r.shader.properties[9].reference == std::string(kTextureIndicesReference) + "0" &&
                  r.shader.properties.back().reference == kMaterialIdReference,
              "property layout (8 properties + 1 inline texture + the textures' places + the material id)");
        check(r.shader.state.instancedMaterials, "instances can bring the material");
        check(generateAndCompile(g, "properties"), "properties");
        for (int space = 0; space < 3; ++space) {
            g.settings.normalSpace = static_cast<NormalSpace>(space);
            check(generateAndCompile(g, "normal_space_" + std::to_string(space)), "normal space " + std::to_string(space));
        }
        g.settings.transparent = true;
        g.settings.alphaClip = true;
        g.settings.cull = CullMode::Off;
        g.settings.blend = BlendMode::Premultiply;
        check(generateAndCompile(g, "transparent_clip_twosided"), "transparent + alpha clip + two sided");
        g.settings.model = MaterialModel::Unlit;
        check(generateAndCompile(g, "unlit"), "unlit");
        check(generateAndCompile(g, "preview_node", normalTex), "node preview");
        // round trip through JSON
        Graph back;
        check(fromJson(toJson(g), back) && toJson(back) == toJson(g), "JSON round trip");
        Graph wrapped;  // a file written as shadergraph_create answers: {"path": ..., "graph": {...}}
        check(fromJson(nlohmann::json{{"path", "Assets/X.shadergraph"}, {"graph", toJson(g)}}, wrapped) && toJson(wrapped) == toJson(g),
              "a graph inside a tool answer loads");
    }

    // --- material types: every input of the Fragment node is connected, in all variants
    for (int type = 0; type < kSurfaceTypeCount; ++type) {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        g.settings.surface = static_cast<SurfaceType>(type);
        const std::string name = "surface_type_" + std::to_string(type);
        const NodeId color = g.add("input.color", 0, 0);
        std::vector<PortDef> ins, outs;
        lib.portsOf(*g.find(g.master(false)), ins, outs, &g);
        check(ins.size() == kFirstSurfaceInput + std::size(kSurfaceInputs), name + ": inputs of the Fragment node");
        for (int i = kFirstSurfaceInput; i < static_cast<int>(ins.size()); ++i) check(g.connect(color, 0, g.master(false), i), name + ": " + ins[static_cast<size_t>(i)].name);
        check(generateAndCompile(g, name), name);
        const CodeGenResult r = generate(g, {name});
        check(r.shader.state.surface == g.settings.surface && r.shader.state.transparent == (g.settings.surface == SurfaceType::Glass), name + ": the shader's state");
        Graph back;
        check(fromJson(toJson(g), back) && back.settings.surface == g.settings.surface && toJson(back) == toJson(g), name + ": JSON round trip");
        check(toJson(g)["settings"].contains("surface") == (type != 0), name + ": only written when it is not the standard one");
    }

    // --- custom function node (inline)
    {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        NodeId n = g.add("util.custom", 0, 0);
        Node* node = g.find(n);
        node->texts["Inputs"] = "float3 Color, float Amount = 0.5, Sampler2D Tex";
        node->texts["Outputs"] = "float3 Out, float Mask";
        node->texts["Body"] = "Mask = Amount;\nOut = Color * Tex.Sample(float2(0.5, 0.5)).rgb * Mask;";
        check(g.connect(n, 0, g.master(false), 0), "custom function connects");
        check(generateAndCompile(g, "custom_inline"), "custom function (inline)");
    }

    // --- reliefs from height maps: Standard Relief, and when a graph cuts the surface at the relief's outline
    {
        Graph g, back;
        std::string error;
        check(fromJson(me::editor::reliefGraph(), g, &error), "Standard Relief: " + error);
        check(fromJson(toJson(g), back) && toJson(back) == toJson(g), "Standard Relief: JSON round trip");
        const CodeGenResult r = generate(g, {"standard_relief"});
        check(r.ok() && r.shader.state.silhouettes && !r.shader.state.alphaClip && r.shader.state.clips() && r.shader.find(kSilhouettesReference), "Standard Relief cuts its outline");
        check(r.source.find("#define ME_RELIEF 1") != std::string::npos, "Standard Relief tells the shader library");
        check(r.source.find(".Sample(") == std::string::npos && r.source.find(".SampleGrad(") != std::string::npos, "every map is read with the surface's own slopes");
        check(generateAndCompile(g, "standard_relief"), "Standard Relief compiles");
        for (const bool on : {true, false}) {  // the switch on the node itself
            Graph own = makeDefaultGraph(MaterialModel::Lit);
            const NodeId relief = own.add(kReliefNode, 0, 0), color = own.add("texture.sample", 0, 0);
            own.find(relief)->values[3] = {on ? 1.0f : 0.0f, 0, 0, 0};
            check(own.connect(relief, 0, color, 1) && own.connect(color, 0, own.master(false), 0), "a relief's UV goes into Sample Texture 2D");
            const CodeGenResult o = generate(own, {"own_relief"});
            check(o.ok() && o.shader.state.silhouettes == on, std::string("a relief with its outline ") + (on ? "on" : "off"));
        }
        const CodeGenResult plain = generate(makeDefaultGraph(MaterialModel::Lit), {"plain"});
        check(!plain.shader.state.clips() && plain.source.find("ME_RELIEF") == std::string::npos, "a graph without a relief is as it was");
    }

    // --- Layered Lit: the engine's graph of layers, the same file in every project
    {
        const Graph g = makeLayeredLitGraph();
        check(toJson(g) == toJson(makeLayeredLitGraph()), "Layered Lit is always the same");
        Graph back;
        check(fromJson(toJson(g), back) && toJson(back) == toJson(g), "Layered Lit: JSON round trip");
        const CodeGenResult r = generate(g, {"layered_lit"});
        const ShaderProperty *normal = r.shader.find("_NormalMap4"), *base = r.shader.find("_BaseMap");
        check(r.ok() && r.shader.textureCount == 15 && normal && normal->textureDefault == TextureDefault::Normal && base &&
                  r.shader.find("_ThreeSides2") && r.shader.find("_HeightBlend") && r.shader.find(std::string(kTextureIndicesReference) + "3"),
              "Layered Lit: five sets of maps, and room for them in the texture table");
        check(generateAndCompile(g, "layered_lit"), "Layered Lit compiles");
        // written into a project once; an edited file stays as it is
        const fs::path root = g_work / "layered_project";
        fs::remove_all(root);
        fs::create_directories(root / "Assets");
        std::string error;
        bool created = false;
        {
            AssetDatabase assets;
            check(assets.open(root, &error) && ensureLayeredLit(assets, &error, &created) && created, "Layered Lit is written into a project");
            created = false;
            check(ensureLayeredLit(assets, &error, &created) && !created, "... once");
        }
        const fs::path file = root / "Assets/Shaders/Layered Lit.shadergraph";
        check(loadGraph(file, back) && toJson(back) == toJson(g), "the file is the graph");
        std::ofstream(file, std::ios::binary) << "{}";
        AssetDatabase again;
        check(again.open(root, &error) && ensureLayeredLit(again, &error) && again.find(kLayeredLitId) && fs::file_size(file) == 2, "an edited Layered Lit is kept");
        // a node whose maps nobody picked: no bumps (white would lean the normal)
        Graph single = makeDefaultGraph(MaterialModel::Lit);
        const NodeId layer = single.add("layers.add", 0, 0), blend = single.add("layers.blend", 0, 0);
        for (int port = 0; port < 3; ++port) single.connect(layer, port, blend, port);
        single.connect(blend, 0, single.master(false), 0);
        single.connect(blend, 1, single.master(false), 1);
        const CodeGenResult s = generate(single, {"one_layer"});
        const ShaderProperty* bumps = s.shader.find("_Tex" + std::to_string(layer) + "_5");
        check(s.ok() && bumps && bumps->textureDefault == TextureDefault::Normal, "Add Layer: an empty normal map is flat");
    }

    // --- loops are refused
    {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        NodeId a = g.add("math.add", 0, 0), b = g.add("math.add", 0, 0);
        check(g.connect(a, 0, b, 0), "a -> b");
        check(!g.connect(b, 0, a, 0), "b -> a refused (loop)");
    }

    // --- subgraphs: inputs, outputs, textures, nesting, live constants, errors
    {
        auto addProperty = [](Graph& g, const std::string& name, ShaderPropertyType type, std::array<float, 4> value) {
            Property p;
            p.id = g.newPropertyId();
            p.name = name;
            p.reference = g.uniqueReference(referenceFromName(name));
            p.type = type;
            p.value = value;
            g.properties.push_back(p);
            const NodeId n = g.add("property", 0, 0);
            g.find(n)->texts["Property"] = p.id;
            return n;
        };
        // A: Out = sample(Tex).rgb * Tint.rgb * Scale; Mask = Scale
        Graph a = makeDefaultSubgraph();
        a.properties.clear();
        a.nodes.clear();
        a.links.clear();
        a.outputs = {{"Out", PortType::Vec3}, {"Mask", PortType::Float}};
        const NodeId aOut = a.add("master.subgraph", 300, 0);
        const NodeId tint = addProperty(a, "Tint", ShaderPropertyType::Color, {1, 0.5f, 0.25f, 1});
        const NodeId scale = addProperty(a, "Scale", ShaderPropertyType::Float, {2, 0, 0, 0});
        const NodeId tex = addProperty(a, "Tex", ShaderPropertyType::Texture2D, {0, 0, 0, 0});
        const NodeId sample = a.add("texture.sample", 0, 0), mul1 = a.add("math.multiply", 0, 0), mul2 = a.add("math.multiply", 0, 0);
        check(a.connect(tex, 0, sample, 0), "subgraph: texture input -> sample");
        check(a.connect(sample, 0, mul1, 0) && a.connect(tint, 0, mul1, 1), "subgraph: sample x tint");
        check(a.connect(mul1, 0, mul2, 0) && a.connect(scale, 0, mul2, 1), "subgraph: x scale");
        check(a.connect(mul2, 0, aOut, 0) && a.connect(scale, 0, aOut, 1), "subgraph: outputs connect");
        // save and load: the outputs and the flag survive
        {
            Graph back;
            check(fromJson(toJson(a), back) && back.subgraph && back.outputs.size() == 2 && back.outputs[1].type == PortType::Float &&
                      back.subgraphOutput() && !back.master(false) && back.links.size() == a.links.size(),
                  "subgraph: JSON round trip");
        }
        check(generateAndCompile(a, "subgraph_alone"), "subgraph compiles alone (preview of its first output)");
        const uint64_t idA = 0x5ab0000000000001ull, idB = 0x5ab0000000000002ull, idSelf = 0x5ab0000000000003ull;
        SubgraphLibrary::instance().set(idA, "Tinted Texture", a);

        // B uses A: Out = A(Scale = Amount).Out
        Graph b = makeDefaultSubgraph();
        b.properties.clear();
        b.nodes.clear();
        b.links.clear();
        const NodeId bOut = b.add("master.subgraph", 300, 0);
        const NodeId amount = addProperty(b, "Amount", ShaderPropertyType::Float, {0.5f, 0, 0, 0});
        const NodeId innerA = b.add(subgraphNodeType(idA), 0, 0);
        check(b.connect(amount, 0, innerA, 1), "nested: property -> subgraph input");
        check(b.connect(innerA, 0, bOut, 0), "nested: subgraph output -> Output");
        SubgraphLibrary::instance().set(idB, "Nested", b);

        lib.setProjectNodes(SubgraphLibrary::instance().nodeDefs());  // what scanSubgraphs gives the editor
        {
            const NodeDef* def = lib.find(subgraphNodeType(idA));
            Node n;
            n.type = subgraphNodeType(idA);
            std::vector<PortDef> ins, outs;
            lib.portsOf(n, ins, outs);
            check(def && def->name == "Tinted Texture" && def->category == "Subgraphs", "subgraph node type in the library");
            check(ins.size() == 3 && ins[0].color && ins[1].type == PortType::Float && ins[2].type == PortType::Texture2D && outs.size() == 2,
                  "subgraph node ports = properties + outputs");
        }

        Graph g = makeDefaultGraph(MaterialModel::Lit);
        const NodeId nb = g.add(subgraphNodeType(idB), 0, 0);
        const NodeId na = g.add(subgraphNodeType(idA), 0, 200);
        g.find(na)->values[0] = {0.2f, 0.8f, 0.2f, 1};  // Tint typed on the node
        const NodeId texProp = addProperty(g, "Albedo", ShaderPropertyType::Texture2D, {0, 0, 0, 0});
        check(g.connect(texProp, 0, na, 2), "parent texture property -> subgraph texture input");
        const NodeId add = g.add("math.add", 0, 0);
        check(g.connect(nb, 0, add, 0) && g.connect(na, 0, add, 1), "subgraph outputs -> Add");
        check(g.connect(add, 0, g.master(false), 0) && g.connect(na, 1, g.master(false), 2), "-> Base Color, Metallic");
        check(subgraphsUsed(g).size() == 2, "subgraphsUsed finds nested subgraphs");

        const FlatGraph flat = flattenSubgraphs(g);
        check(!hasSubgraphs(flat.graph) && flat.errors.empty(), "flattening removes every subgraph node");
        check(flat.outputs.count({na, 1}) == 1 && flat.inputs.size() == 3 + 1, "flattening maps the top-level inputs and outputs");
        check(generateAndCompile(g, "subgraph_parent"), "graph with nested subgraphs compiles");
        check(generateAndCompile(g, "subgraph_preview", na), "preview of a subgraph node compiles");
        {
            CodeGenOptions o;
            o.name = "subgraph_live";
            o.liveConstants = true;
            const CodeGenResult r = generate(g, o);
            bool tintLive = false, albedo = false;
            for (const ShaderProperty& p : r.shader.properties) {
                tintLive |= p.reference == liveReference(na, 0);
                albedo |= p.reference == "_Albedo";
            }
            check(r.ok() && tintLive && albedo, "a value typed on a subgraph node is a live constant of that node");
            std::array<float, 4> v{};
            check(liveConstantValue(g, na, 0, v) && v[1] > 0.5f && v[1] < 0.7f, "its live value is the linear color");
            bool mapped = true;
            for (const auto& [line, node] : r.nodeLines) mapped &= g.find(node) != nullptr;
            check(mapped, "code of copied nodes is attributed to nodes of the graph");
            check(compile("subgraph_live", r.source, r.shader.textureCount), "live subgraph graph compiles");
        }
        // a subgraph inside itself, a missing one
        {
            Graph self = makeDefaultSubgraph();
            self.add(subgraphNodeType(idSelf), 0, 0);
            SubgraphLibrary::instance().set(idSelf, "Self", self);
            Graph p = makeDefaultGraph(MaterialModel::Lit);
            const NodeId s1 = p.add(subgraphNodeType(idSelf), 0, 0);
            const NodeId missing = p.add(subgraphNodeType(0x5ab00000000000ffull), 0, 0);
            CodeGenOptions o;
            o.name = "subgraph_errors";
            const CodeGenResult r = generate(p, o);
            bool selfError = false, missingError = false;
            for (const CodeGenError& e : r.errors) {
                selfError |= e.node == s1 && e.message.find("uses itself") != std::string::npos;
                missingError |= e.node == missing && e.message.find("missing") != std::string::npos;
            }
            check(selfError && missingError, "a subgraph inside itself and a missing subgraph are errors on their nodes");
        }
    }

    std::cout << nodes << " nodes, " << (g_failures ? std::to_string(g_failures) + " FAILED" : std::string("all passed")) << "\n";
    return g_failures ? 1 : 0;
}

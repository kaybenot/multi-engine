// Shader graph tests: every node of the library is generated into a graph (fragment and vertex
// stage) and compiled with slangc, plus property types, settings, previews, custom functions and
// node libraries. Usage: shadergraph_tests <slangc> <shader lib dir> <work dir> [--each]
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
#include "NodeLibrary.h"

using namespace me;
using namespace me::shadergraph;
namespace fs = std::filesystem;

namespace {

std::string g_slangc, g_lib;
fs::path g_work;
int g_failures = 0;

std::string quote(const std::string& s) { return "\"" + s + "\""; }

bool compile(const std::string& name, const std::string& source) {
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
    for (int compat = 0; compat < 3; ++compat)  // 2: WebGPU (WGSL)
    for (const char* entryName : {"vsMain", "psMain", "psShadow", "psGBuffer"}) {
        const std::string entry = entryName;
        if (entry == "psGBuffer" && !gbuffer) continue;
        const char* stage = entry == "vsMain" ? "vertex" : "fragment";
        const std::string suffix = compat == 2 ? ".webgpu" : compat ? ".compat" : "";
        const fs::path spv = g_work / (name + "." + entry + suffix + (compat == 2 ? ".wgsl" : ".spv"));
        const fs::path log = g_work / (name + "." + entry + suffix + ".log");
        std::string cmd = quote(g_slangc) + " " + quote(src.string()) + " -I " + quote(g_lib) + (compat == 2 ? " -target wgsl" : " -target spirv") +
                          (compat == 2 ? " -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1" : compat ? " -profile spirv_1_3 -D ME_TIER_COMPAT=1" : "") + " -fvk-use-entrypoint-name -entry " + entry +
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
    return compile(name, r.source);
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
        check(r.ok() && r.shader.textureCount == 2 && r.shader.properties.size() == 9, "property layout (8 properties + 1 inline texture)");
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

    // --- loops are refused
    {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        NodeId a = g.add("math.add", 0, 0), b = g.add("math.add", 0, 0);
        check(g.connect(a, 0, b, 0), "a -> b");
        check(!g.connect(b, 0, a, 0), "b -> a refused (loop)");
    }

    std::cout << nodes << " nodes, " << (g_failures ? std::to_string(g_failures) + " FAILED" : std::string("all passed")) << "\n";
    return g_failures ? 1 : 0;
}

// VFX Graph tests: every template, every block in every context it may be in and every VFX
// operator go through code generation and slangc (all entry points of every generated file),
// plus documents (JSON round trip, several Flow links into one input) and curves / gradients.
// Usage: vfx_graph_tests <slangc> <shader lib dir> <work dir> <VFX shader lib dir>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "VfxCodeGen.h"
#include "VfxGraph.h"
#include "VfxNodes.h"

using namespace me;
using namespace me::vfxgraph;
namespace fs = std::filesystem;
using shadergraph::NodeLibrary;
using shadergraph::PortDef;

namespace {

std::string g_slangc, g_lib, g_vfxLib;
fs::path g_work;
int g_failures = 0, g_compiled = 0;

std::string quote(const std::string& s) { return "\"" + s + "\""; }

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

// compat: the Compat tier's variant (SPIR-V 1.3 with ME_TIER_COMPAT=1, as the editor compiles it);
// its SPIR-V version is checked too (a Vulkan 1.1 device loads nothing newer)
// webgpu: the WebGPU variant (WGSL, ME_TIER_COMPAT=1 ME_BACKEND_WEBGPU=1) instead
bool compileFile(const std::string& name, const GeneratedFile& file, std::vector<uint32_t>* words = nullptr, bool compat = false, bool webgpu = false) {
    std::string stem = name + "_" + file.name + (webgpu ? "_webgpu" : compat ? "_compat" : "");
    for (char& c : stem)
        if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
    const fs::path src = g_work / (stem + ".slang");
    const fs::path spv = g_work / (stem + (webgpu ? ".wgsl" : ".spv"));
    const fs::path log = g_work / (stem + ".log");
    {
        std::ofstream out(src);
        out << file.source;
    }
    std::string cmd = quote(g_slangc) + " " + quote(src.string()) + " -I " + quote(g_vfxLib) + " -I " + quote(g_lib) +
                      (webgpu ? " -target wgsl -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1" : " -target spirv") + " -fvk-use-entrypoint-name";
    if (compat && !webgpu) cmd += " -profile spirv_1_3 -D ME_TIER_COMPAT=1";
    for (const std::string& e : file.entries) {
        const size_t colon = e.find(':');
        cmd += " -entry " + e.substr(0, colon) + " -stage " + e.substr(colon + 1);
    }
    cmd += " -o " + quote(spv.string()) + " > " + quote(log.string()) + " 2>&1";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";
#endif
    ++g_compiled;
    if (std::system(cmd.c_str()) != 0) {
        std::ifstream in(log);
        std::stringstream text;
        text << in.rdbuf();
        std::cerr << "FAIL slangc " << stem << ":\n" << text.str().substr(0, 3000) << "\n";
        return false;
    }
    std::vector<uint32_t> local;
    std::vector<uint32_t>& out = words ? *words : local;
    {
        std::ifstream in(spv, std::ios::binary | std::ios::ate);
        const size_t size = static_cast<size_t>(in.tellg());
        out.assign((size + 3) / 4, 0u);
        in.seekg(0);
        in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    }
    if (compat && !webgpu) {
        const bool spirv13 = out.size() > 1 && out[1] <= 0x00010300u;
        check(spirv13, stem + ": Compat SPIR-V is 1.3 or older");
        if (!spirv13) return false;
    }
    return true;
}

// Generates and compiles; false (and a failure) on any error. `expectGen` false: codegen errors
// are allowed (returns false without failing).
// `effectOut`: the compiled effect is written there (render_tests --vfx plays it on the GPU).
bool build(const std::string& name, const VfxDocument& doc, bool expectGen = true, const fs::path& effectOut = {}) {
    shadergraph::CodeGenOptions o;
    o.name = name;
    VfxCodeGenResult r = generateEffect(doc, o);
    if (!r.ok()) {
        if (expectGen) {
            std::string all;
            for (const auto& e : r.errors) all += " [" + std::to_string(e.node) + "] " + e.message;
            check(false, name + ": code generation:" + all);
        }
        return false;
    }
    bool ok = true;
    for (const GeneratedFile& f : r.files) {
        std::vector<uint32_t> words, compatWords, wgslWords;
        const bool fileOk = compileFile(name, f, &words) && compileFile(name, f, &compatWords, true) && compileFile(name, f, &wgslWords, true, true);
        check(fileOk, name + ": " + f.name);
        ok &= fileOk;
        if (!fileOk || effectOut.empty()) continue;
        if (f.system < 0) {
            r.effect.propertyShader.vertexSpirv = r.effect.propertyShader.fragmentSpirv = words;
            r.effect.propertyShader.compatVertexSpirv = r.effect.propertyShader.compatFragmentSpirv = compatWords;
            r.effect.propertyShader.wgslVertex = r.effect.propertyShader.wgslFragment = wgslWords;
        } else if (f.output < 0) {
            vfx::EffectSystem& sys = r.effect.systems[static_cast<size_t>(f.system)];
            sys.initSpirv = sys.updateSpirv = words;
            sys.initSpirvCompat = sys.updateSpirvCompat = compatWords;
            sys.initWgsl = sys.updateWgsl = wgslWords;
        } else {
            CompiledShader& sh = r.effect.systems[static_cast<size_t>(f.system)].outputs[static_cast<size_t>(f.output)].shader;
            sh.vertexSpirv = sh.fragmentSpirv = words;
            sh.compatVertexSpirv = sh.compatFragmentSpirv = compatWords;
            sh.wgslVertex = sh.wgslFragment = wgslWords;
        }
    }
    if (ok && !effectOut.empty()) {
        std::string error;
        check(vfx::writeCompiledEffect(effectOut, r.effect, &error), name + ": write " + error);
        vfx::CompiledEffect back;
        check(vfx::readCompiledEffect(effectOut, back, &error) && back.systems.size() == r.effect.systems.size(), name + ": read back " + error);
    }
    return ok;
}

NodeId contextOfKind(const VfxDocument& doc, ContextKind kind) {
    for (const auto& n : doc.graph.nodes)
        if (contextKind(n.type) == kind) return n.id;
    return shadergraph::kNoNode;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::cerr << "usage: vfx_graph_tests <slangc> <shader lib dir> <work dir> <VFX shader lib dir>\n";
        return 2;
    }
    g_slangc = argv[1];
    g_lib = argv[2];
    g_work = argv[3];
    g_vfxLib = argv[4];  // me_vfx*.slang (package me.vfx's shaders/lib), on top of the renderer's library
    std::error_code ec;
    fs::create_directories(g_work / "effects", ec);
    registerVfxNodes(NodeLibrary::instance());

    // ---- curves and gradients
    {
        const auto keys = parseCurve("0:0, 0.5:1, 1:0");
        check(keys.keys.size() == 3, "curve keys");
        check(std::abs(keys.evaluate(0.5f) - 1.0f) < 1e-4f, "curve value");
        check(std::abs(keys.evaluate(0.125f) - 0.15625f) < 1e-4f, "a curve written as pairs eases (smoothstep)");
        check(formatCurve(keys) == "0:0, 0.5:1, 1:0", "an easing curve stays pairs");
        check(formatCurve(parseCurve("0:0.1, 0.333:1.2")) == "0:0.1, 0.333:1.2", "short numbers");
        check(curveFunction("f", keys).find("return vfxCurveSegment(t, 0.5, 1.0, 1.0, 0.0, 1);") != std::string::npos, "an easing curve's code");
        check(parseCurve("nonsense").evaluate(0.3f) == 1.0f && parseCurve("[]").evaluate(0.3f) == 1.0f, "no keys: 1");
        Curve any = Curve::lines({{0, 1}, {0.5f, 0}, {1, 2}});
        check(parseCurve(formatCurve(any)) == any, "lines round trip");
        any.after = CurveWrap::PingPong;
        any.keys[1].interpolation = CurveInterpolation::Cubic;
        any.keys[1].tangent = CurveTangent::Broken;
        any.keys[1].outTangent = 3.0f;
        any.keys[1].outWeight = 0.7f;
        check(parseCurve(formatCurve(any)) == any, "any curve round trip");

        // files from before curves knew how they go between their keys: an "Interpolation" option stood beside them
        VfxDocument doc = makeTemplate(Template::Simple);
        const NodeId update = contextOfKind(doc, ContextKind::Update);
        const NodeId smooth = doc.addBlock(update, "vfx.life.size"), linear = doc.addBlock(update, "vfx.life.size"), untouched = doc.addBlock(update, "vfx.life.size");
        doc.graph.find(smooth)->texts["Curve"] = doc.graph.find(linear)->texts["Curve"] = "0:0, 0.5:1, 1:0";
        doc.graph.find(smooth)->choices["Interpolation"] = 0;
        doc.graph.find(linear)->choices["Interpolation"] = doc.graph.find(untouched)->choices["Interpolation"] = 1;
        doc.graph.find(untouched)->texts.erase("Curve");
        VfxDocument back;
        check(fromJson(toJson(doc), back), "an old file loads");
        check(back.graph.find(smooth)->texts["Curve"] == "0:0, 0.5:1, 1:0", "a smooth curve stays as it was");
        check(parseCurve(back.graph.find(linear)->texts["Curve"]) == Curve::lines({{0, 0}, {0.5f, 1}, {1, 0}}), "a linear curve becomes straight lines");
        check(parseCurve(back.graph.find(untouched)->texts["Curve"]) == Curve::lines({{0, 0}, {0.15f, 1}, {1, 0.6f}}), "the option's default too");
        check(!back.graph.find(linear)->choices.count("Interpolation"), "the old option is gone");

        // every kind of piece and end compiles
        Curve all = Curve::lines({{0, 0}, {0.2f, 1}, {0.4f, 0.5f}, {0.6f, 2}, {1, 1}});
        all.keys[1].interpolation = CurveInterpolation::Constant;
        all.keys[2].interpolation = all.keys[3].interpolation = CurveInterpolation::Cubic;
        all.keys[3].tangent = CurveTangent::Free;
        all.keys[3].inTangent = all.keys[3].outTangent = 4.0f;
        all.keys[3].outWeight = 0.8f;
        for (int wrap = 0; wrap < 4; ++wrap) {
            all.before = all.after = static_cast<CurveWrap>(wrap);
            back.graph.find(linear)->texts["Curve"] = formatCurve(all);
            build("curve_" + std::string(curveWrapName(all.after)), back);
        }
        const auto g = parseGradient("0:1 0 0 1, 1:0 0 1 0");
        float c[4];
        evaluateGradient(g, 0.5f, c);
        check(std::abs(c[0] - 0.5f) < 1e-3f && std::abs(c[3] - 0.5f) < 1e-3f, "gradient value");
    }

    // ---- templates: JSON round trip + compile
    for (const TemplateInfo& t : templates()) {
        const VfxDocument doc = makeTemplate(t.id);
        VfxDocument back;
        std::string error;
        check(fromJson(toJson(doc), back, &error), std::string("template json ") + t.name + " " + error);
        check(back.graph.links.size() == doc.graph.links.size() && back.graph.nodes.size() == doc.graph.nodes.size(),
              std::string("template round trip keeps nodes and links: ") + t.name);
        std::string file = t.name;
        for (char& ch : file)
            if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
        build(std::string("template_") + t.name, back, true, g_work / "effects" / (file + ".vfxc"));
    }

    // ---- several Flow links into one input survive saving
    {
        VfxDocument doc = makeTemplate(Template::Simple);
        const NodeId init = contextOfKind(doc, ContextKind::Initialize);
        const NodeId event = doc.addNode("vfx.ctx.event", -400, 0);
        doc.graph.find(event)->texts["Name"] = "Burst";
        const size_t before = doc.graph.links.size();
        check(doc.connect(event, 0, init, 0), "second flow link");
        check(doc.graph.links.size() == before + 1, "flow input keeps its first link");
        VfxDocument back;
        fromJson(toJson(doc), back);
        check(back.graph.links.size() == before + 1, "flow links survive JSON");
        build("flow_two_sources", back);
        check(!doc.connect(init, 0, init, 0), "no link to itself");
    }

    // ---- every block in every context it may be in
    const VfxDocument base = makeTemplate(Template::Simple);
    const std::pair<ContextKind, uint8_t> contexts[] = {{ContextKind::Spawn, kSpawnBlock},
                                                        {ContextKind::Initialize, kInitBlock},
                                                        {ContextKind::Update, kUpdateBlock},
                                                        {ContextKind::OutputQuad, kOutputBlock}};
    int blocks = 0;
    for (const auto& def : NodeLibrary::instance().all()) {
        const uint8_t where = blockContexts(def.id);
        if (!where) continue;
        ++blocks;
        for (const auto& [kind, bit] : contexts) {
            if (!(where & bit)) continue;
            VfxDocument doc = base;
            const NodeId context = contextOfKind(doc, kind);
            if (!context) continue;
            const NodeId b = doc.addBlock(context, def.id);
            if (def.id == "vfx.pos.mesh") doc.graph.find(b)->choices["Source"] = 1;  // the entity's model: no asset needed
            // trigger blocks need a system to spawn into
            if (def.id.rfind("vfx.trigger.", 0) == 0) {
                const NodeId init = doc.addNode("vfx.ctx.init", 600, 0);
                const NodeId update = doc.addNode("vfx.ctx.update", 600, 300);
                const NodeId quad = doc.addNode("vfx.ctx.quad", 600, 600);
                doc.connect(b, 0, init, 0);
                doc.connect(init, 0, update, 0);
                doc.connect(update, 0, quad, 0);
            }
            // Position: Mesh is also played on the GPU (render_tests --vfx: the entity has a model there),
            // on the Compat tier through bound buffers instead of device addresses
            const bool play = def.id == "vfx.pos.mesh" && kind == ContextKind::Initialize;
            build("block_" + def.id + "_" + contextTitle(kind), doc, true, play ? g_work / "effects" / "Position_Mesh.vfxc" : fs::path{});
        }
    }
    check(blocks > 40, "the block library is there");

    // ---- every VFX operator (into a Set Custom Attribute of its type, in a context that takes it)
    int operators = 0;
    for (const auto& def : NodeLibrary::instance().all()) {
        if (def.id.rfind("vfx.op.", 0) != 0) continue;
        ++operators;
        bool accepted = false;
        for (const auto& [kind, bit] : contexts) {
            if (kind == ContextKind::Spawn) continue;
            VfxDocument doc = base;
            const NodeId context = contextOfKind(doc, kind);
            const NodeId op = doc.addNode(def.id, -400, 0);
            std::vector<PortDef> ins, outs;
            NodeLibrary::instance().portsOf(*doc.graph.find(op), ins, outs, &doc.graph);
            if (outs.empty()) break;
            const int n = std::max(1, shadergraph::components(outs[0].type));
            const NodeId set = doc.addBlock(context, "vfx.custom.set");
            doc.graph.find(set)->choices["Type"] = n - 1;
            doc.graph.find(set)->texts["Name"] = "probe";
            doc.connect(op, 0, set, 0);
            shadergraph::CodeGenOptions o;
            if (!generateEffect(doc, o).ok()) continue;  // not available in this context
            accepted = true;
            build("op_" + def.id + "_" + contextTitle(kind), doc);
        }
        if (!accepted) {  // fragment-only operators (Scene Color): into the output's surface
            VfxDocument doc = base;
            const NodeId quad = contextOfKind(doc, ContextKind::OutputQuad);
            const NodeId op = doc.addNode(def.id, -400, 0);
            std::vector<PortDef> ins, outs;
            NodeLibrary::instance().portsOf(*doc.graph.find(quad), ins, outs, &doc.graph);
            for (size_t i = 0; i < ins.size(); ++i)
                if (ins[i].name == "Emission") doc.connect(op, 0, quad, static_cast<int>(i));
            accepted = build("op_" + def.id + "_surface", doc);
        }
        check(accepted, def.id + ": usable in some context");
    }
    check(operators > 15, "the operator library is there");

    std::cout << g_compiled << " files compiled, " << g_failures << " failures\n";
    return g_failures ? 1 : 0;
}

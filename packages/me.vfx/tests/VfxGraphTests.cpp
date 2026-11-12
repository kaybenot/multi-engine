// VFX Graph tests: every template, every block in every context it may be in and every VFX
// operator go through code generation and slangc (all entry points of every generated file),
// plus documents (JSON round trip, several Flow links into one input) and curves / gradients.
// Usage: vfx_graph_tests <slangc> <shader lib dir> <work dir>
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

std::string g_slangc, g_lib;
fs::path g_work;
int g_failures = 0, g_compiled = 0;

std::string quote(const std::string& s) { return "\"" + s + "\""; }

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        std::cerr << "FAIL " << what << "\n";
    }
}

bool compileFile(const std::string& name, const GeneratedFile& file, std::vector<uint32_t>* words = nullptr) {
    std::string stem = name + "_" + file.name;
    for (char& c : stem)
        if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
    const fs::path src = g_work / (stem + ".slang");
    const fs::path spv = g_work / (stem + ".spv");
    const fs::path log = g_work / (stem + ".log");
    {
        std::ofstream out(src);
        out << file.source;
    }
    std::string cmd = quote(g_slangc) + " " + quote(src.string()) + " -I " + quote(g_lib) + " -target spirv -fvk-use-entrypoint-name";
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
    if (words) {
        std::ifstream in(spv, std::ios::binary | std::ios::ate);
        const size_t size = static_cast<size_t>(in.tellg());
        words->resize(size / 4);
        in.seekg(0);
        in.read(reinterpret_cast<char*>(words->data()), static_cast<std::streamsize>(size));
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
        std::vector<uint32_t> words;
        const bool fileOk = compileFile(name, f, &words);
        check(fileOk, name + ": " + f.name);
        ok &= fileOk;
        if (!fileOk || effectOut.empty()) continue;
        if (f.system < 0) {
            r.effect.propertyShader.vertexSpirv = r.effect.propertyShader.fragmentSpirv = words;
        } else if (f.output < 0) {
            r.effect.systems[static_cast<size_t>(f.system)].initSpirv = r.effect.systems[static_cast<size_t>(f.system)].updateSpirv = words;
        } else {
            CompiledShader& sh = r.effect.systems[static_cast<size_t>(f.system)].outputs[static_cast<size_t>(f.output)].shader;
            sh.vertexSpirv = sh.fragmentSpirv = words;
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
    if (argc < 4) {
        std::cerr << "usage: vfx_graph_tests <slangc> <shader lib dir> <work dir>\n";
        return 2;
    }
    g_slangc = argv[1];
    g_lib = argv[2];
    g_work = argv[3];
    std::error_code ec;
    fs::create_directories(g_work / "effects", ec);
    registerVfxNodes(NodeLibrary::instance());

    // ---- curves and gradients
    {
        const auto keys = parseCurve("0:0, 0.5:1, 1:0");
        check(keys.size() == 3, "curve keys");
        check(std::abs(evaluateCurve(keys, 0.5f, false) - 1.0f) < 1e-4f, "curve value");
        check(std::abs(evaluateCurve(keys, 0.25f, false) - 0.5f) < 1e-4f, "curve linear");
        check(parseCurve(formatCurve(keys)).size() == 3, "curve round trip");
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
            build("block_" + def.id + "_" + contextTitle(kind), doc);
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

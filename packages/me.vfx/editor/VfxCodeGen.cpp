#include "VfxCodeGen.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>

namespace me::vfxgraph {

using namespace shadergraph;

namespace {

std::vector<float> numbers(const std::string& text) {
    std::vector<float> out;
    std::istringstream in(text);
    float v;
    while (in >> v) out.push_back(v);
    return out;
}
float number(const Node& n, const std::string& option, float fallback) {
    auto it = n.texts.find(option);
    const std::vector<float> v = it == n.texts.end() ? std::vector<float>{} : numbers(it->second);
    return v.empty() ? fallback : v[0];
}
Vec3 vec3(const Node& n, const std::string& option, Vec3 fallback) {
    auto it = n.texts.find(option);
    const std::vector<float> v = it == n.texts.end() ? std::vector<float>{} : numbers(it->second);
    return v.size() >= 3 ? Vec3{v[0], v[1], v[2]} : fallback;
}
int choiceOf(const Node& n, const std::string& option, int fallback = 0) {
    auto it = n.choices.find(option);
    if (it != n.choices.end()) return it->second;
    if (const NodeDef* def = NodeLibrary::instance().find(n.type))
        for (const OptionDef& o : def->options)
            if (o.name == option) return o.defaultChoice;
    return fallback;
}
std::string textOf(const Node& n, const std::string& option) {
    auto it = n.texts.find(option);
    if (it != n.texts.end()) return it->second;
    if (const NodeDef* def = NodeLibrary::instance().find(n.type))
        for (const OptionDef& o : def->options)
            if (o.name == option) return o.defaultText;
    return {};
}

std::vector<const Link*> linksTo(const Graph& g, NodeId node, int input) {
    std::vector<const Link*> out;
    for (const Link& l : g.links)
        if (l.toNode == node && l.toPort == input) out.push_back(&l);
    return out;
}
std::vector<const Link*> linksFrom(const Graph& g, NodeId node, int output) {
    std::vector<const Link*> out;
    for (const Link& l : g.links)
        if (l.fromNode == node && l.fromPort == output) out.push_back(&l);
    return out;
}

// A stored attribute and where it lives in the particle buffer.
struct Stored {
    std::string field;  // member of VfxParticle
    int components = 1;
    bool isUint = false;
    int slot = 0, offset = 0;  // float4 index, first component
};

const char* kSwizzle = "xyzw";

std::string swizzle(int offset, int count) { return std::string(kSwizzle + offset, kSwizzle + offset + count); }

struct SystemPlan {
    NodeId init = kNoNode, update = kNoNode;
    std::vector<NodeId> outputs;
    std::vector<NodeId> spawns;              // Spawn contexts
    std::vector<NodeId> events;              // Event contexts linked straight to Initialize
    std::vector<std::pair<NodeId, int>> parents;  // trigger blocks (and their system) that spawn into it
    std::vector<int> targets;                // systems this one sends GPU events to
    std::string simBody;
};

std::string readable(const std::string& s) {
    std::string out;
    for (char c : s) out += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    return out.empty() ? std::string("System") : out;
}

}  // namespace

ContextKind& currentContext() {
    thread_local ContextKind kind = ContextKind::None;
    return kind;
}

std::string customAttributeName(const std::string& name) {
    std::string out;
    for (char c : name) out += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    if (out.empty()) out = "value";
    return out;
}

NodeId GeneratedFile::nodeAtLine(int line) const {
    NodeId best = kNoNode;
    for (const auto& [l, node] : nodeLines)
        if (l <= line) best = node;
    return best;
}

VfxCodeGenResult generateEffect(const VfxDocument& doc, const CodeGenOptions& options) {
    VfxCodeGenResult result;
    const Graph& g = doc.graph;
    NodeEmitter emitter(g, options);
    auto err = [&](NodeId node, const std::string& message) { emitter.error(node, message); };
    auto enabledBlocks = [&](NodeId context) {
        std::vector<NodeId> out;
        auto it = doc.blocks.find(context);
        if (it == doc.blocks.end()) return out;
        for (NodeId b : it->second)
            if (!doc.disabled(b)) out.push_back(b);
        return out;
    };

    // --- systems: every Initialize, ordered left to right
    std::vector<const Node*> inits;
    for (const Node& n : g.nodes)
        if (contextKind(n.type) == ContextKind::Initialize) inits.push_back(&n);
    std::stable_sort(inits.begin(), inits.end(), [](const Node* a, const Node* b) { return a->x != b->x ? a->x < b->x : a->y < b->y; });
    if (inits.empty()) err(kNoNode, "the graph has no Initialize Particle context (a particle system starts there)");
    if (inits.size() > vfx::kMaxSystems) err(kNoNode, "too many particle systems (at most " + std::to_string(vfx::kMaxSystems) + ")");
    std::vector<SystemPlan> systems;
    std::map<NodeId, int> systemOfInit;
    for (const Node* n : inits) {
        if (systems.size() >= vfx::kMaxSystems) break;
        SystemPlan s;
        s.init = n->id;
        systemOfInit[n->id] = static_cast<int>(systems.size());
        // Initialize -> Update -> outputs (outputs may also hang from Initialize directly)
        for (const Link* l : linksFrom(g, n->id, 0)) {
            const Node* to = g.find(l->toNode);
            const ContextKind k = to ? contextKind(to->type) : ContextKind::None;
            if (k == ContextKind::Update) {
                if (s.update) err(to->id, "an Initialize context continues into one Update context");
                else s.update = to->id;
            } else if (isOutput(k)) {
                s.outputs.push_back(to->id);
            }
        }
        if (s.update)
            for (const Link* l : linksFrom(g, s.update, 0)) {
                const Node* to = g.find(l->toNode);
                if (to && isOutput(contextKind(to->type))) s.outputs.push_back(to->id);
            }
        if (s.outputs.size() > vfx::kMaxOutputs) err(n->id, "a system has at most " + std::to_string(vfx::kMaxOutputs) + " outputs");
        systems.push_back(std::move(s));
    }
    // which system a block (trigger) belongs to: through its context
    auto systemOfContext = [&](NodeId context) -> int {
        for (size_t i = 0; i < systems.size(); ++i) {
            if (systems[i].init == context || systems[i].update == context) return static_cast<int>(i);
            for (NodeId o : systems[i].outputs)
                if (o == context) return static_cast<int>(i);
        }
        return -1;
    };
    // what spawns each system
    for (size_t i = 0; i < systems.size(); ++i) {
        SystemPlan& s = systems[i];
        for (const Link* l : linksTo(g, s.init, 0)) {
            const Node* from = g.find(l->fromNode);
            if (!from) continue;
            const ContextKind k = contextKind(from->type);
            if (k == ContextKind::Spawn) s.spawns.push_back(from->id);
            else if (k == ContextKind::Event) s.events.push_back(from->id);
            else if (isBlock(from->type)) {
                const int parent = systemOfContext(doc.contextOf(from->id));
                if (parent < 0) err(from->id, "this block is not in a context of a particle system");
                else s.parents.push_back({from->id, parent});
            }
        }
        if (s.spawns.empty() && s.events.empty() && s.parents.empty())
            err(s.init, "nothing spawns this system: link a Spawn context, an Event or a Trigger Event block to it");
        std::set<int> parentSystems;
        for (const auto& [block, parent] : s.parents) parentSystems.insert(parent);
        if (parentSystems.size() > 1) err(s.init, "GPU events into one system come from one other system at most");
        for (int p : parentSystems) {
            auto& targets = systems[static_cast<size_t>(p)].targets;
            if (std::find(targets.begin(), targets.end(), static_cast<int>(i)) == targets.end()) targets.push_back(static_cast<int>(i));
            if (targets.size() > vfx::kMaxEventTargets)
                err(systems[static_cast<size_t>(p)].init, "a system sends GPU events into at most " + std::to_string(vfx::kMaxEventTargets) + " systems");
        }
    }

    // --- custom attributes (name -> components)
    std::map<std::string, int> customs;
    for (const Node& n : g.nodes)
        if (n.type == "vfx.custom.set" || n.type == "vfx.op.custom") {
            int& c = customs[customAttributeName(textOf(n, "Name"))];
            c = std::max(c, choiceOf(n, "Type") + 1);
        }

    // --- code of every context (one emitter: the property block and helpers are shared)
    auto scope = [&](const std::function<void()>& body) {
        emitter.beginScope();
        emitter.line("    {");
        emitter.line("    MEGraphInput IN = vfxGraphInput(P);");
        body();
        emitter.line("    }");
    };
    auto blocksInto = [&](NodeId context, ContextKind kind, bool skipTriggers) {
        const uint8_t bit = contextBit(kind);
        for (NodeId b : enabledBlocks(context)) {
            const Node* bn = g.find(b);
            if (!bn) continue;
            if (!(blockContexts(bn->type) & bit)) {
                const NodeDef* def = NodeLibrary::instance().find(bn->type);
                err(b, (def ? def->name : bn->type) + " does not work in " + contextTitle(kind));
                continue;
            }
            if (skipTriggers && bn->type.rfind("vfx.trigger.", 0) == 0) continue;
            scope([&] { emitter.emit(b); });
        }
    };

    struct OutputCode {
        NodeId context = kNoNode;
        ContextKind kind = ContextKind::None;
        std::string vertex, fragment;
        int textureProperty = -1;
        bool textured = false, normal = false;
    };
    std::vector<std::vector<OutputCode>> outputCode(systems.size());
    std::vector<std::string> initBodies(systems.size()), updateBodies(systems.size());

    for (size_t si = 0; si < systems.size(); ++si) {
        SystemPlan& s = systems[si];
        // Initialize
        currentContext() = ContextKind::Initialize;
        emitter.beginStage(true);
        blocksInto(s.init, ContextKind::Initialize, false);
        initBodies[si] = emitter.takeLines();
        // Update (+ lights, GPU events)
        currentContext() = ContextKind::Update;
        emitter.beginStage(true);
        std::string update;
        if (s.update) blocksInto(s.update, ContextKind::Update, true);
        update = emitter.takeLines();
        const Node* un = s.update ? g.find(s.update) : nullptr;
        const bool integrate = !un || choiceOf(*un, "Integrate Position") == 0;
        const bool rotate = !un || choiceOf(*un, "Integrate Rotation") == 0;
        const bool age = !un || choiceOf(*un, "Age Particles") == 0;
        const bool reap = !un || choiceOf(*un, "Reap Particles") == 0;
        if (integrate) update += "    P.position += P.velocity * dt;\n";
        if (rotate && (update.find("P.angularVelocity") != std::string::npos || initBodies[si].find("P.angularVelocity") != std::string::npos))
            update += "    P.angle += P.angularVelocity * dt;\n";
        if (age) update += "    P.age += dt;\n";
        if (reap) update += "    if (P.age >= P.lifetime) alive = false;\n";
        for (NodeId o : s.outputs) {
            const Node* on = g.find(o);
            if (!on || contextKind(on->type) != ContextKind::OutputLight) continue;
            scope([&] {
                const bool alpha = choiceOf(*on, "Multiply by Alpha") == 0;
                emitter.line("    // #node " + std::to_string(o) + " Output Particle Light");
                emitter.line("    if (alive) vfxEmitLight(vfxSimToWorld(P.position), " + emitter.input(o, 1) + (alpha ? " * saturate(P.alpha)" : "") + ", " +
                             emitter.input(o, 2) + ", " + emitter.input(o, 3) + ");");
            });
            for (NodeId b : enabledBlocks(o)) err(b, "a light output has no blocks");
        }
        if (s.update)
            for (NodeId b : enabledBlocks(s.update)) {
                const Node* bn = g.find(b);
                if (!bn || bn->type.rfind("vfx.trigger.", 0) != 0) continue;
                const std::vector<const Link*> to = linksFrom(g, b, 0);
                const Node* target = to.empty() ? nullptr : g.find(to.front()->toNode);
                if (!target || contextKind(target->type) != ContextKind::Initialize) {
                    err(b, "link Spawn to the Initialize context of the system to spawn into");
                    continue;
                }
                const int ts = systemOfInit.count(target->id) ? systemOfInit[target->id] : -1;
                auto slot = std::find(s.targets.begin(), s.targets.end(), ts);
                if (ts < 0 || slot == s.targets.end()) continue;
                const int targetSlot = static_cast<int>(slot - s.targets.begin());
                const uint32_t capacity = static_cast<uint32_t>(std::clamp(number(*target, "Capacity", 1024), 1.0f, static_cast<float>(vfx::kMaxCapacity)));
                scope([&] {
                    emitter.line("    // #node " + std::to_string(b) + " Trigger Event");
                    const std::string count = emitter.input(b, 0);
                    std::string condition, n;
                    if (bn->type == "vfx.trigger.die") condition = "!alive", n = count;
                    else if (bn->type == "vfx.trigger.rate") condition = "alive", n = count + " * dt + vfxRandom(SEED, " + std::to_string(b * 16 + 5) + "u)";
                    else if (bn->type == "vfx.trigger.collide") condition = "collided > 0.0", n = count;
                    else condition = "alive", n = count;
                    emitter.line("    if (" + condition + ") vfxSendEvent(" + std::to_string(targetSlot) + ", " + std::to_string(ts) + ", " + std::to_string(capacity) +
                                 ", vfxSimToWorld(P.position), vfxSimDirToWorld(P.velocity), float4(P.color, P.alpha), P.size, P.age, P.lifetime, uint(max(" + n +
                                 ", 0.0)));");
                });
            }
        update += emitter.takeLines();
        updateBodies[si] = update;

        // outputs that draw: blocks per particle (vertex stage), the surface (fragment stage)
        for (NodeId o : s.outputs) {
            const Node* on = g.find(o);
            const ContextKind kind = on ? contextKind(on->type) : ContextKind::None;
            if (kind != ContextKind::OutputQuad && kind != ContextKind::OutputMesh && kind != ContextKind::OutputStrip) continue;
            const bool strip = kind == ContextKind::OutputStrip;
            OutputCode oc;
            oc.context = o;
            oc.kind = kind;
            currentContext() = kind;
            emitter.beginStage(true);
            blocksInto(o, kind, false);
            if (strip) scope([&] { emitter.line("    P.scale.x *= " + emitter.input(o, 5) + ";  // Width"); });
            oc.vertex = emitter.takeLines();
            emitter.beginStage(false);
            emitter.line("    // #node " + std::to_string(o) + " " + contextTitle(kind));
            oc.textured = g.linkTo(o, 1) != nullptr || (on->textures.count(1) && on->textures.at(1) != 0);
            oc.textureProperty = emitter.textureInput(o, 1);
            emitter.line("    float4 mainTex = vfxSampleFlipbook(" + emitter.textureName(oc.textureProperty) + ", IN);");
            emitter.line("    s.baseColor = " + emitter.input(o, 2) + " * mainTex.rgb;");
            emitter.line("    s.alpha = " + emitter.input(o, 3) + " * mainTex.a;");
            emitter.line("    s.emission = " + emitter.input(o, 4) + ";");
            if (!strip) {
                oc.normal = g.linkTo(o, 5) != nullptr;
                if (oc.normal) emitter.line("    s.normal = " + emitter.input(o, 5) + ";");
                emitter.line("    s.metallic = " + emitter.input(o, 6) + ";");
                emitter.line("    s.smoothness = " + emitter.input(o, 7) + ";");
                emitter.line("    s.alphaClip = " + emitter.input(o, 8) + ";");
            }
            oc.fragment = emitter.takeLines();
            outputCode[si].push_back(std::move(oc));
        }
    }
    currentContext() = ContextKind::None;
    emitter.layoutProperties();
    std::vector<ShaderProperty> properties = emitter.properties();

    // --- the shared part of every file: properties, textures, helpers of the nodes
    std::string shared;
    shared += "struct MEMaterial\n{\n    float4 p[" + std::to_string(std::max<size_t>(1, properties.size())) + "];\n};\n";
    shared += "[[vk::binding(1, 0)]] ConstantBuffer<MEMaterial> meMaterial;\n";
    uint32_t textureCount = 0;
    for (const ShaderProperty& p : properties)
        if (p.type == ShaderPropertyType::Texture2D) {
            shared += "[[vk::binding(" + std::to_string(p.slot) + ", 1)]] Sampler2D meTexture" + std::to_string(p.slot) + ";  // " + p.reference + "\n";
            ++textureCount;
        }
    shared += "\n" + emitter.globals();

    const std::string name = options.name.empty() ? std::string("Effect") : options.name;
    vfx::CompiledEffect& fx = result.effect;
    fx.name = name;
    fx.properties = properties;
    fx.uniformBytes = static_cast<uint32_t>(std::max<size_t>(1, properties.size()) * 16);
    auto shaderBase = [&](const std::string& shaderName) {
        CompiledShader sh;
        sh.name = shaderName;
        sh.properties = properties;
        sh.uniformBytes = fx.uniformBytes;
        sh.textureCount = textureCount;
        sh.state.cull = CullMode::Off;
        sh.state.vertexSource = static_cast<uint8_t>(ShaderVertexSource::ParticleQuad);
        return sh;
    };

    // the particle struct of a system: every attribute in it, the used ones stored
    auto particleCode = [&](const std::string& usage, bool simulation, uint32_t& strideOut) {
        std::string s = "struct VfxParticle\n{\n";
        for (const Attribute& a : attributes())
            s += std::string("    ") + (a.readOnly ? "uint" : typeName(a.type)) + " " + a.name + ";\n";
        s += "    uint seed;\n";
        for (const auto& [n, c] : customs) s += std::string("    ") + typeName(vectorOf(c)) + " custom_" + n + ";\n";
        s += "};\n\n";
        s += "VfxParticle vfxDefaultParticle()\n{\n    VfxParticle p;\n";
        for (const Attribute& a : attributes()) {
            if (a.readOnly) {
                s += std::string("    p.") + a.name + " = 0;\n";
                continue;
            }
            const std::array<float, 4> v{a.value[0], a.value[1], a.value[2], a.value[3]};
            s += std::string("    p.") + a.name + " = " + literal(a.type, v) + ";\n";
        }
        s += "    p.seed = 0;\n";
        for (const auto& [n, c] : customs) s += "    p.custom_" + n + " = " + literal(vectorOf(c), {0, 0, 0, 0}) + ";\n";
        s += "    return p;\n}\n\n";
        // storage: float4 0 = position + age, 1 = velocity + lifetime, then the rest packed
        std::vector<Stored> stored = {{"seed", 1, true}, {"particleId", 1, true}};
        for (const Attribute& a : attributes()) {
            const std::string f = a.name;
            if (f == "position" || f == "velocity" || f == "age" || f == "lifetime" || f == "particleId") continue;
            if (usage.find("P." + f) != std::string::npos) stored.push_back({f, components(a.type), false});
        }
        for (const auto& [n, c] : customs) stored.push_back({"custom_" + n, c, false});
        std::stable_sort(stored.begin() + 2, stored.end(), [](const Stored& a, const Stored& b) { return a.components > b.components; });
        std::vector<int> used;  // components used per slot (slots from 2)
        for (Stored& st : stored) {
            size_t k = 0;
            while (k < used.size() && used[k] + st.components > 4) ++k;
            if (k == used.size()) used.push_back(0);
            st.slot = static_cast<int>(k) + 2;
            st.offset = used[k];
            used[k] += st.components;
        }
        const uint32_t stride = 2 + static_cast<uint32_t>(used.size());
        strideOut = stride;
        s += "#define VFX_STRIDE " + std::to_string(stride) + "\n";
        s += "VfxParticle vfxLoad(uint index)\n{\n    VfxParticle p = vfxDefaultParticle();\n    uint b = index * VFX_STRIDE;\n";
        s += "    float4 d0 = vfxParticles[b], d1 = vfxParticles[b + 1];\n    p.position = d0.xyz;\n    p.age = d0.w;\n    p.velocity = d1.xyz;\n    p.lifetime = d1.w;\n";
        for (size_t k = 0; k < used.size(); ++k) s += "    float4 d" + std::to_string(k + 2) + " = vfxParticles[b + " + std::to_string(k + 2) + "];\n";
        for (const Stored& st : stored) {
            const std::string src = "d" + std::to_string(st.slot) + "." + swizzle(st.offset, st.components);
            s += "    p." + st.field + " = " + (st.isUint ? "asuint(" + src + ")" : src) + ";\n";
        }
        s += "    return p;\n}\n\n";
        if (simulation) {
            s += "void vfxStore(uint index, VfxParticle p)\n{\n    uint b = index * VFX_STRIDE;\n";
            s += "    vfxParticles[b] = float4(p.position, p.age);\n    vfxParticles[b + 1] = float4(p.velocity, p.lifetime);\n";
            for (size_t k = 0; k < used.size(); ++k) s += "    float4 d" + std::to_string(k + 2) + " = 0;\n";
            for (const Stored& st : stored) {
                const std::string v = st.isUint ? "asfloat(p." + st.field + ")" : "p." + st.field;
                s += "    d" + std::to_string(st.slot) + "." + swizzle(st.offset, st.components) + " = " + v + ";\n";
            }
            for (size_t k = 0; k < used.size(); ++k) s += "    vfxParticles[b + " + std::to_string(k + 2) + "] = d" + std::to_string(k + 2) + ";\n";
            s += "}\n\n";
        }
        // what shader graph nodes see as IN in the simulation and in output blocks
        s += "MEGraphInput vfxGraphInput(VfxParticle P)\n{\n    MEGraphInput g;\n";
        s += "    g.instance.position = vfxEffectPosition();\n    g.instance.yaw = 0;\n    g.instance.scale = vfxEffectScale();\n    g.instance.pitch = 0;\n";
        s += "    g.instance.tint = float4(P.color, P.alpha);\n    g.instance.roll = 0;\n    g.instance.highlight = 0;\n";
        s += "    g.positionWS = vfxSimToWorld(P.position);\n    g.positionOS = P.position;\n";
        s += "    g.normalWS = float3(0, 1, 0);\n    g.normalOS = float3(0, 1, 0);\n    g.tangentWS = float3(1, 0, 0);\n    g.tangentOS = float3(1, 0, 0);\n";
        s += "    g.bitangentWS = float3(0, 0, 1);\n    g.bitangentOS = float3(0, 0, 1);\n    g.bindPositionOS = P.position;\n    g.bindNormalOS = float3(0, 1, 0);\n";
        s += "    g.viewVectorWS = meFrame.cameraPos.xyz - g.positionWS;\n    g.viewDirWS = meViewDirection(g.positionWS);\n";
        s += "    g.uv0 = float4(0.5, 0.5, 0.5, 0.5);\n    g.vertexColor = float4(P.color, P.alpha);\n    g.color = g.vertexColor;\n";
        s += "    g.clipPos = meWorldToClip(g.positionWS);\n    g.screenPos = float4(g.clipPos.xy / max(abs(g.clipPos.w), 1e-6) * float2(0.5, -0.5) + 0.5, 0, 1);\n";
        s += "    g.pixelPos = float4(g.screenPos.x * meFrame.screen.x, (1.0 - g.screenPos.y) * meFrame.screen.y, 0, 1);\n";
        s += "    g.frontFace = true;\n    g.instanceId = P.particleId;\n    g.vertexId = 0;\n    return g;\n}\n\n";
        return s;
    };
    auto header = [&](const std::string& what, bool worldSpace, bool simulation) {
        std::string h = "// Generated by the Multi Engine VFX Graph from \"" + name + "\" (" + what + ") - do not edit.\n";
        if (simulation) h += "#define VFX_SIMULATION\n";
        h += std::string("#define VFX_WORLD_SPACE ") + (worldSpace ? "1" : "0") + "\n";
        h += "#define VFX_SPAWN_INDEX spawnIndex\n";
        return h;
    };
    const std::string includes = "#include \"me_vfx.slang\"\n#include \"me_lighting.slang\"\n#include \"me_nodes.slang\"\n\n";
    const std::string surfaceStruct =
        "struct SGSurface\n{\n    float3 baseColor;\n    float3 normal;\n    float metallic;\n    float smoothness;\n    float3 emission;\n    float occlusion;\n"
        "    float alpha;\n    float alphaClip;\n};\n\n";
    const std::string surfaceDefaults =
        "    SGSurface s;\n    s.baseColor = IN.color.rgb;\n    s.normal = float3(0, 0, 1);\n    s.metallic = 0.0;\n    s.smoothness = 0.5;\n"
        "    s.emission = float3(0, 0, 0);\n    s.occlusion = 1.0;\n    s.alpha = IN.color.a;\n    s.alphaClip = 0.5;\n";
    const std::string locals = "    uint spawnIndex = 0;\n    float dt = vfxDeltaTime();\n";

    // --- the files
    for (size_t si = 0; si < systems.size(); ++si) {
        const SystemPlan& s = systems[si];
        const Node& init = *g.find(s.init);
        vfx::EffectSystem sys;
        sys.name = textOf(init, "Name");
        if (sys.name.empty()) sys.name = "System " + std::to_string(si + 1);
        sys.capacity = static_cast<uint32_t>(std::clamp(number(init, "Capacity", 1024), 1.0f, static_cast<float>(vfx::kMaxCapacity)));
        sys.worldSpace = choiceOf(init, "Space") == 1;
        sys.boundsCenter = vec3(init, "Bounds Center", sys.boundsCenter);
        sys.boundsSize = vec3(init, "Bounds Size", sys.boundsSize);
        sys.lodDistance = std::max(number(init, "LOD Distance", 0), 0.0f);
        for (int t : s.targets) sys.eventTargets.push_back(static_cast<uint32_t>(t));
        if (!s.parents.empty()) sys.eventParent = s.parents.front().second;

        // usage: what the simulation and the outputs read or write
        std::string usage = initBodies[si] + updateBodies[si];
        for (const OutputCode& oc : outputCode[si]) usage += oc.vertex + oc.fragment;
        // new particles inherit what an event or a parent particle carries
        std::string inherit = "    P.position = S.fromEvent ? vfxWorldToSim(S.position) : vfxLocalToSim(float3(0, 0, 0));\n";
        inherit += "    if (S.fromEvent) P.velocity = vfxWorldDirToSim(S.velocity);\n";
        if (usage.find("P.color") != std::string::npos) inherit += "    if (S.fromEvent) P.color = S.color.rgb;\n";
        if (usage.find("P.alpha") != std::string::npos) inherit += "    if (S.fromEvent) P.alpha = S.color.a;\n";
        if (usage.find("P.size") != std::string::npos) inherit += "    if (S.fromEvent) P.size = S.size;\n";
        sys.depthCollision = updateBodies[si].find("vfxSceneDepthAt") != std::string::npos;
        // Position: Mesh: one mesh per system
        bool meshSampling = false;
        for (NodeId ctx : {s.init, s.update})
            for (NodeId b : enabledBlocks(ctx)) {
                const Node* bn = g.find(b);
                if (!bn || bn->type != "vfx.pos.mesh") continue;
                const bool entity = choiceOf(*bn, "Source") == 1;
                const uint64_t mesh = entity ? 0 : AssetDatabase::idFromString(textOf(*bn, "Mesh"));
                if (!entity && !mesh) err(b, "pick the mesh (a model asset), or Source: This Entity's Model");
                if (meshSampling && (entity != sys.sampleEntity || mesh != sys.sampleMesh))
                    err(b, "a system samples one mesh: use the same Source and Mesh in every Position: Mesh block");
                sys.sampleEntity = entity;
                sys.sampleMesh = mesh;
                meshSampling = true;
            }
        // trails: as many points as the longest strip output asks for, as often as the most frequent
        for (NodeId o : s.outputs) {
            const Node* on = g.find(o);
            if (!on || contextKind(on->type) != ContextKind::OutputStrip) continue;
            const uint32_t points = static_cast<uint32_t>(std::clamp(number(*on, "Points", 24), 2.0f, static_cast<float>(vfx::kMaxTrailPoints)));
            const float interval = std::max(number(*on, "Sample Interval", 0.02f), 0.0f);
            sys.trailInterval = sys.trailPoints ? std::min(sys.trailInterval, interval) : interval;
            sys.trailPoints = std::max(sys.trailPoints, points);
            if (static_cast<uint64_t>(sys.capacity) * sys.trailPoints * 16 > (256ull << 20))
                err(o, "the trails would need over 256 MB: fewer Points or a smaller Capacity");
        }
        uint32_t stride = 2;
        const std::string particle = particleCode(usage, true, stride);
        sys.stride = stride;

        GeneratedFile sim;
        sim.name = readable(sys.name) + ".sim";
        sim.system = static_cast<int>(si);
        sim.entries = {"csInit:compute", "csUpdate:compute"};
        sim.source = header("system \"" + sys.name + "\": simulation", sys.worldSpace, true) + "#define VFX_TRAIL " + std::to_string(sys.trailPoints) + "\n" +
                     "#define VFX_MESH_SAMPLING " + std::string(meshSampling ? "1" : "0") + "\n" + includes + shared + particle;
        sim.source += "VfxParticle vfxNewParticle(VfxSource S, uint seed, uint id)\n{\n    VfxParticle P = vfxDefaultParticle();\n    P.seed = seed;\n    P.particleId = id;\n";
        sim.source += inherit + "    uint SEED = seed;\n    uint spawnIndex = S.spawnIndex;\n    float dt = vfxDeltaTime();\n";
        sim.source += "    // #node " + std::to_string(s.init) + " Initialize Particle\n" + initBodies[si] + "    return P;\n}\n\n";
        sim.source += "bool vfxUpdateParticle(inout VfxParticle P)\n{\n    bool alive = true;\n    float collided = 0.0;\n";
        sim.source += "    uint SEED = P.seed ^ vfxHash(uint(vfxPush.time.z) * 0x9E3779B9u);\n" + locals;
        sim.source += "    // #node " + std::to_string(s.update ? s.update : s.init) + " Update Particle\n" + updateBodies[si] + "    return alive;\n}\n\n";
        sim.source += "#include \"me_vfx_sim.slang\"\n";
        result.files.push_back(std::move(sim));

        // outputs
        int outputIndex = 0;
        for (NodeId o : s.outputs) {
            const Node& on = *g.find(o);
            const ContextKind kind = contextKind(on.type);
            vfx::EffectOutput out;
            out.name = std::string(contextTitle(kind));
            if (kind == ContextKind::OutputLight) {
                out.kind = vfx::OutputKind::Light;
                sys.lights = true;
                sys.outputs.push_back(std::move(out));
                ++outputIndex;
                continue;
            }
            const OutputCode* oc = nullptr;
            for (const OutputCode& c : outputCode[si])
                if (c.context == o) oc = &c;
            if (!oc) continue;
            const bool mesh = kind == ContextKind::OutputMesh;
            const bool strip = kind == ContextKind::OutputStrip;
            out.kind = mesh ? vfx::OutputKind::Mesh : strip ? vfx::OutputKind::Strip : vfx::OutputKind::Quad;
            // blend: quads list Additive first, meshes Opaque first
            static const int quadBlend[] = {0, 1, 2, 3, 4};   // Additive, Alpha, Premultiplied, Opaque, Alpha Clip
            static const int meshBlend[] = {3, 4, 1, 0, 2};   // Opaque, Alpha Clip, Alpha, Additive, Premultiplied -> the quad order
            const int choice = std::clamp(choiceOf(on, "Blend"), 0, strip ? 2 : 4);  // strips: Additive, Alpha, Premultiplied
            const int blend = mesh ? meshBlend[choice] : quadBlend[choice];
            const bool transparent = blend <= 2;
            CompiledShader sh = shaderBase(sys.name + " / " + out.name);
            sh.state.vertexSource = static_cast<uint8_t>(mesh ? ShaderVertexSource::ParticleMesh : strip ? ShaderVertexSource::ParticleStrip : ShaderVertexSource::ParticleQuad);
            sh.state.transparent = transparent;
            sh.state.blend = blend == 0 ? BlendMode::Additive : blend == 2 ? BlendMode::Premultiply : BlendMode::Alpha;
            sh.state.depthWrite = !transparent;
            sh.state.alphaClip = blend == 4;
            sh.state.cull = mesh ? CullMode::Back : CullMode::Off;
            sh.state.queue = static_cast<int32_t>(number(on, "Queue", 0));
            const int sort = choiceOf(on, "Sort");
            out.sort = !strip && transparent && (sort == 1 || (sort == 0 && blend != 0));
            if (out.sort && sys.capacity > vfx::kMaxSortedCapacity) {
                err(o, "sorting works for systems of up to " + std::to_string(vfx::kMaxSortedCapacity) + " particles (Sort: Off, or a smaller Capacity)");
                out.sort = false;
            }
            out.castShadows = mesh && !transparent && choiceOf(on, "Cast Shadows") == 0;
            const float soft = transparent ? std::max(number(on, "Soft Particles", 0), 0.0f) : 0.0f;
            out.sceneDepth = soft > 0.0f;
            int shape = mesh || strip ? 0 : choiceOf(on, "Shape");
            if (!mesh && !strip) shape = shape == 0 ? (oc->textured ? 0 : 1) : shape - 1;
            const std::vector<float> flip = numbers(textOf(on, "Flipbook"));
            const int columns = flip.size() >= 2 ? std::max(0, static_cast<int>(flip[0])) : 0;
            const int rows = flip.size() >= 2 ? std::max(1, static_cast<int>(flip[1])) : 1;
            if (mesh) {
                out.mesh = AssetDatabase::idFromString(textOf(on, "Mesh"));
                if (!out.mesh) err(o, "pick the mesh to draw (a model asset)");
            }

            GeneratedFile file;
            file.name = readable(sys.name) + ".output" + std::to_string(outputIndex);
            file.system = static_cast<int>(si);
            file.output = outputIndex;
            file.entries = {"vsMain:vertex", "psMain:fragment"};
            std::string defs = header("system \"" + sys.name + "\": " + out.name, sys.worldSpace, false);
            defs += "#define VFX_OUTPUT_MESH " + std::string(mesh ? "1" : "0") + "\n";
            defs += "#define VFX_TRAIL " + std::to_string(sys.trailPoints) + "\n";
            if (strip) {
                const float trailTime = std::max(number(on, "Trail Time", 0), 0.0f);
                defs += "#define VFX_OUTPUT_STRIP 1\n";
                defs += "#define VFX_TRAIL_TIMED " + std::string(trailTime > 0.0f ? "1" : "0") + "\n#define VFX_TRAIL_TIME " + floatLiteral(trailTime) + "\n";
                defs += "#define VFX_TRAIL_TAPER " + floatLiteral(std::clamp(number(on, "Taper", 1), 0.0f, 1.0f)) + "\n";
                defs += "#define VFX_TRAIL_FADE " + floatLiteral(std::clamp(number(on, "Fade", 1), 0.0f, 1.0f)) + "\n";
                defs += "#define VFX_TRAIL_UV " + std::to_string(choiceOf(on, "Texture") == 1 ? 1 : 0) + "\n";
            }
            defs += "#define VFX_ORIENT " + std::to_string(mesh ? 0 : choiceOf(on, "Orientation")) + "\n";
            defs += "#define VFX_STRETCH " + floatLiteral(mesh ? 0.0f : number(on, "Stretch", 0.05f)) + "\n";
            defs += "#define VFX_SORTED " + std::string(out.sort ? "1" : "0") + "\n";
            defs += "#define VFX_SOFT_PARTICLES " + std::string(soft > 0.0f ? "1" : "0") + "\n#define VFX_SOFT " + floatLiteral(soft) + "\n";
            defs += "#define VFX_SHAPE " + std::to_string(shape) + "\n";
            defs += "#define VFX_FLIPBOOK_COLUMNS " + std::to_string(columns) + "\n#define VFX_FLIPBOOK_ROWS " + std::to_string(rows) + "\n";
            defs += "#define VFX_FLIPBOOK_BLEND " + std::string(choiceOf(on, "Flipbook Blend") == 1 ? "1" : "0") + "\n";
            defs += "#define ME_UNLIT " + std::string(!strip && choiceOf(on, "Lighting") == (mesh ? 0 : 1) ? "0" : "1") + "\n";
            defs += "#define ME_TRANSPARENT " + std::string(transparent ? "1" : "0") + "\n";
            defs += "#define ME_PREMULTIPLY " + std::string(blend == 2 ? "1" : "0") + "\n";
            defs += "#define ME_ALPHA_CLIP " + std::string(blend == 4 ? "1" : "0") + "\n";
            defs += "#define ME_HAS_NORMAL " + std::string(oc->normal ? "1" : "0") + "\n";
            uint32_t unused = 0;
            file.source = defs + includes + shared + particleCode(usage, false, unused);
            file.source += "void vfxOutputParticle(inout VfxParticle P)\n{\n    uint SEED = P.seed;\n" + locals;
            file.source += oc->vertex + "}\n\n" + surfaceStruct;
            file.source += "SGSurface sgSurface(MEGraphInput IN, VfxParticle P)\n{\n    uint SEED = P.seed;\n" + locals + surfaceDefaults;
            file.source += oc->fragment + "    return s;\n}\n\n#include \"me_vfx_output.slang\"\n";
            out.sceneColor = (oc->vertex + oc->fragment).find("vfxSceneColor.") != std::string::npos;
            out.shader = sh;
            sys.outputs.push_back(std::move(out));
            result.files.push_back(std::move(file));
            ++outputIndex;
        }

        // spawn programs (CPU): numbers or blackboard properties only
        auto value = [&](NodeId block, int input) {
            vfx::EffectValue v;
            const Node* bn = g.find(block);
            std::vector<PortDef> ins, outs;
            NodeLibrary::instance().portsOf(*bn, ins, outs, &g);
            if (input < static_cast<int>(ins.size())) v.constant = ins[static_cast<size_t>(input)].value;
            if (auto it = bn->values.find(input); it != bn->values.end()) v.constant = it->second;
            if (const Link* l = g.linkTo(block, input)) {
                const Node* src = g.find(l->fromNode);
                if (src && src->type == "property") v.property = emitter.propertyIndex(textOf(*src, "Property"));
                else err(block, "spawn blocks take numbers or blackboard properties (the CPU decides the spawning)");
            }
            return v;
        };
        auto eventNames = [&](NodeId context, int input, const std::string& fallback) {
            std::vector<std::string> names;
            for (const Link* l : linksTo(g, context, input)) {
                const Node* from = g.find(l->fromNode);
                if (from && contextKind(from->type) == ContextKind::Event) names.push_back(textOf(*from, "Name"));
                else err(context, "Start and Stop take Event contexts");
            }
            if (names.empty()) names.push_back(fallback);
            return names;
        };
        for (NodeId sp : s.spawns) {
            const Node& sn = *g.find(sp);
            vfx::SpawnContext c;
            c.startEvents = eventNames(sp, 0, "OnPlay");
            c.stopEvents = eventNames(sp, 1, "OnStop");
            c.duration = std::max(number(sn, "Loop Duration", 0), 0.0f);
            c.loops = static_cast<int32_t>(std::max(number(sn, "Loop Count", 0), 0.0f));
            c.delay = std::max(number(sn, "Delay", 0), 0.0f);
            for (NodeId b : enabledBlocks(sp)) {
                const Node* bn = g.find(b);
                vfx::SpawnBlock sb;
                if (bn->type == "vfx.spawn.rate") sb.type = vfx::SpawnBlockType::ConstantRate;
                else if (bn->type == "vfx.spawn.burst") sb.type = vfx::SpawnBlockType::SingleBurst;
                else if (bn->type == "vfx.spawn.periodic") sb.type = vfx::SpawnBlockType::PeriodicBurst;
                else if (bn->type == "vfx.spawn.variable") sb.type = vfx::SpawnBlockType::VariableRate;
                else if (bn->type == "vfx.spawn.distance") sb.type = vfx::SpawnBlockType::PerDistance;
                else {
                    err(b, "only spawn blocks go into a Spawn context");
                    continue;
                }
                sb.a = value(b, 0);
                if (sb.type == vfx::SpawnBlockType::SingleBurst || sb.type == vfx::SpawnBlockType::PeriodicBurst || sb.type == vfx::SpawnBlockType::VariableRate)
                    sb.b = value(b, 1);
                if (sb.type == vfx::SpawnBlockType::PeriodicBurst || sb.type == vfx::SpawnBlockType::VariableRate) sb.c = value(b, 2);
                c.blocks.push_back(sb);
            }
            sys.spawners.push_back(std::move(c));
        }
        for (NodeId e : s.events) {
            const Node& en = *g.find(e);
            sys.directEvents.push_back({textOf(en, "Name"), static_cast<uint32_t>(std::max(number(en, "Count", 1), 0.0f))});
        }
        fx.systems.push_back(std::move(sys));
        result.systemContexts.push_back(s.init);
    }

    // --- the property shader: the simulation's material (never drawn)
    {
        GeneratedFile file;
        file.name = "properties";
        file.entries = {"vsMain:vertex", "psMain:fragment"};
        uint32_t unused = 0;
        file.source = header("properties", false, false) + includes + shared + particleCode("", false, unused);
        file.source += "void vfxOutputParticle(inout VfxParticle P)\n{\n}\n\n" + surfaceStruct;
        file.source += "SGSurface sgSurface(MEGraphInput IN, VfxParticle P)\n{\n" + surfaceDefaults + "    return s;\n}\n\n#include \"me_vfx_output.slang\"\n";
        fx.propertyShader = shaderBase(name + " / properties");
        fx.propertyShader.state.transparent = true;
        fx.propertyShader.state.blend = BlendMode::Additive;
        fx.propertyShader.state.depthWrite = false;
        result.files.push_back(std::move(file));
    }

    // texture slots in every file, node lines (compile errors -> nodes)
    for (GeneratedFile& f : result.files) {
        f.source = emitter.finish(std::move(f.source));
        std::istringstream in(f.source);
        std::string l;
        int line = 0;
        while (std::getline(in, l)) {
            ++line;
            const size_t at = l.find("// #node ");
            if (at != std::string::npos) f.nodeLines.push_back({line, static_cast<NodeId>(std::strtoul(l.c_str() + at + 9, nullptr, 10))});
        }
    }
    result.errors = emitter.errors();
    return result;
}

}  // namespace me::vfxgraph

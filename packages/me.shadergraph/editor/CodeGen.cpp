#include "CodeGen.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <regex>
#include <set>
#include <sstream>

#include "NodeLibrary.h"
#include "Subgraph.h"

namespace me::shadergraph {

namespace {

float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

int matrixSize(PortType t) { return t == PortType::Mat2 ? 2 : t == PortType::Mat3 ? 3 : 4; }
PortType matrixOf(int n) { return n <= 2 ? PortType::Mat2 : n == 3 ? PortType::Mat3 : PortType::Mat4; }

struct Resolved {
    std::vector<PortDef> ins, outs;          // definition ports
    std::vector<PortType> inTypes, outTypes;  // dynamic types resolved
    bool done = false;
};

}  // namespace

class Generator;

namespace {

class Context final : public EmitContext {
public:
    Context(Generator& gen, const Node& node, const NodeDef& def, const Resolved& res) : gen_(gen), node_(node), def_(def), res_(res) {}
    const Node& node() const override { return node_; }
    bool vertexStage() const override;
    std::string input(int index) const override;
    bool connected(int index) const override;
    PortType inputType(int index) const override {
        return index >= 0 && index < static_cast<int>(res_.inTypes.size()) ? res_.inTypes[static_cast<size_t>(index)] : PortType::Float;
    }
    std::string output(int index) const override;
    PortType outputType(int index) const override {
        return index >= 0 && index < static_cast<int>(res_.outTypes.size()) ? res_.outTypes[static_cast<size_t>(index)] : PortType::Float;
    }
    std::string texture(int inputIndex) const override;
    std::string texel(int inputIndex) const override;
    std::string unique() const override { return "n" + std::to_string(node_.id); }
    int choice(const std::string& option) const override {
        // "$cOutputSpace" finds the option "Output Space": compare without spaces
        auto squash = [](std::string s) {
            s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
            return s;
        };
        const std::string key = squash(option);
        for (const auto& [name, value] : node_.choices)
            if (squash(name) == key) return value;
        for (const OptionDef& o : def_.options)
            if (squash(o.name) == key) return o.defaultChoice;
        return 0;
    }
    std::string text(const std::string& option) const override {
        auto it = node_.texts.find(option);
        if (it != node_.texts.end()) return it->second;
        for (const OptionDef& o : def_.options)
            if (o.name == option) return o.defaultText;
        return {};
    }
    void line(const std::string& code) override;
    void global(const std::string& key, const std::string& code) override;
    void error(const std::string& message) override;
    std::string expand(const std::string& code) const override;
    void setTextureOutput(int outputIndex, int propertyIndex) override;
    int textureInput(int inputIndex) override { return textureProperty(inputIndex); }
    int propertyIndex(const std::string& propertyId) const override;
    const Graph& graph() const override;
    std::string assetPath(uint64_t asset) const override;

private:
    int textureProperty(int inputIndex) const;
    Generator& gen_;
    const Node& node_;
    const NodeDef& def_;
    const Resolved& res_;
};

}  // namespace

class Generator {
public:
    Generator(const Graph& g, const CodeGenOptions& o)
        : flat(hasSubgraphs(g) ? flattenSubgraphs(g) : FlatGraph{}),
          graph(hasSubgraphs(g) ? flat.graph : g),
          options(o),
          lib(NodeLibrary::instance()) {
        for (const auto& [node, message] : flat.errors) err(node, message);
        previewNode = o.previewNode;
        // previewing a subgraph node: its first output
        if (auto it = flat.outputs.find({previewNode, 0}); it != flat.outputs.end()) previewNode = it->second;
    }

    FlatGraph flat;  // the graph with subgraphs copied in (when it uses any)
    const Graph& graph;
    const CodeGenOptions& options;
    NodeLibrary& lib;
    CodeGenResult result;
    NodeId previewNode = kNoNode;
    std::map<NodeId, Resolved> resolved;
    std::vector<ShaderProperty> properties;  // user properties, then hidden ones (inline textures)
    std::map<std::string, int> propertyById;
    std::map<std::pair<NodeId, int>, int> inlineTextures;
    std::map<std::pair<NodeId, int>, int> liveSlots;
    std::vector<std::string> globalOrder;
    std::map<std::string, std::string> globals;
    // per stage
    bool vertex = false;
    std::set<NodeId> emitted, visiting;
    std::vector<std::string> lines;
    std::map<std::pair<NodeId, int>, std::string> outExpr;

    // A node copied from a subgraph: the subgraph node of the graph being generated.
    NodeId originOf(NodeId node) const {
        auto it = flat.origin.find(node);
        return it != flat.origin.end() ? it->second : node;
    }

    void err(NodeId node, const std::string& message) {
        node = originOf(node);
        for (const CodeGenError& e : result.errors)
            if (e.node == node && e.message == message) return;
        result.errors.push_back({node, message});
    }

    void addUserProperties() {
        for (const Property& p : graph.properties) {
            ShaderProperty sp;
            sp.name = p.name;
            sp.reference = p.reference;
            sp.type = p.type;
            sp.value = p.value;
            sp.hdr = p.hdr;
            sp.slider = p.slider;
            sp.rangeMin = p.rangeMin;
            sp.rangeMax = p.rangeMax;
            sp.exposed = p.exposed;
            sp.texture = p.texture;
            sp.textureDefault = p.textureDefault;
            sp.filter = p.filter;
            sp.wrap = p.wrap;
            propertyById[p.id] = static_cast<int>(properties.size());
            properties.push_back(std::move(sp));
        }
    }

    int inlineTexture(const Node& node, int input) {
        auto key = std::make_pair(node.id, input);
        auto it = inlineTextures.find(key);
        if (it != inlineTextures.end()) return it->second;
        ShaderProperty sp;
        // the input of a subgraph node: named after it, so the editor's preview finds the texture picked there
        std::pair<NodeId, int> named = key;
        if (auto alias = flat.inputs.find(key); alias != flat.inputs.end()) named = alias->second;
        sp.name = "Texture (node " + std::to_string(originOf(named.first)) + ")";
        sp.reference = "_Tex" + std::to_string(named.first) + "_" + std::to_string(named.second);
        sp.type = ShaderPropertyType::Texture2D;
        sp.exposed = false;
        auto t = node.textures.find(input);
        sp.texture = t != node.textures.end() ? t->second : 0;
        // the node can say what an empty slot samples (Sample Texture 2D: Type = Normal -> flat normal)
        auto d = node.choices.find("Default");
        if (d != node.choices.end()) sp.textureDefault = static_cast<TextureDefault>(std::clamp(d->second, 0, 3));
        else if (const std::vector<PortDef>& ins = resolved[node.id].ins; input >= 0 && input < static_cast<int>(ins.size())) sp.textureDefault = ins[static_cast<size_t>(input)].texture;
        auto f = node.choices.find("Filter");
        if (f != node.choices.end()) sp.filter = static_cast<SamplerFilter>(std::clamp(f->second, 0, 2));
        auto w = node.choices.find("Wrap");
        if (w != node.choices.end()) sp.wrap = static_cast<SamplerWrap>(std::clamp(w->second, 0, 2));
        const int index = static_cast<int>(properties.size());
        properties.push_back(std::move(sp));
        inlineTextures[key] = index;
        return index;
    }

    Resolved& resolve(NodeId id) {
        Resolved& res = resolved[id];
        if (res.done) return res;
        res.done = true;  // also guards against loops
        const Node* node = graph.find(id);
        if (!node) return res;
        lib.portsOf(*node, res.ins, res.outs, &graph);
        int width = 0, matrix = 0;
        for (size_t i = 0; i < res.ins.size(); ++i) {
            const Link* link = graph.linkTo(id, static_cast<int>(i));
            if (!link) continue;
            Resolved& src = resolve(link->fromNode);
            if (link->fromPort < 0 || link->fromPort >= static_cast<int>(src.outTypes.size())) continue;
            const PortType t = src.outTypes[static_cast<size_t>(link->fromPort)];
            if (res.ins[i].type == PortType::Dynamic) width = std::max(width, std::max(1, components(t)));
            if (res.ins[i].type == PortType::DynamicMatrix && isMatrix(t)) matrix = std::max(matrix, matrixSize(t));
        }
        if (width == 0) width = 1;
        if (matrix == 0) matrix = 4;
        auto concrete = [&](PortType t) {
            if (t == PortType::Dynamic) return vectorOf(width);
            if (t == PortType::DynamicMatrix) return matrixOf(matrix);
            return t;
        };
        for (const PortDef& p : res.ins) res.inTypes.push_back(concrete(p.type));
        for (const PortDef& p : res.outs) res.outTypes.push_back(concrete(p.type));
        return res;
    }

    std::string bindingExpr(Binding b, PortType want) {
        std::string expr;
        PortType type = PortType::Vec3;
        switch (b) {
            case Binding::UV0: expr = "IN.uv0", type = PortType::Vec4; break;
            case Binding::PositionOS: expr = "IN.positionOS"; break;
            case Binding::PositionWS: expr = "IN.positionWS"; break;
            case Binding::NormalOS: expr = "IN.normalOS"; break;
            case Binding::NormalWS: expr = "IN.normalWS"; break;
            case Binding::TangentOS: expr = "IN.tangentOS"; break;
            case Binding::TangentWS: expr = "IN.tangentWS"; break;
            case Binding::ViewDirWS: expr = "IN.viewDirWS"; break;
            case Binding::VertexColor: expr = "IN.vertexColor", type = PortType::Vec4; break;
            case Binding::TintedColor: expr = "IN.color", type = PortType::Vec4; break;
            case Binding::TintedAlpha: expr = "IN.color.a", type = PortType::Float; break;
            case Binding::ScreenPos: expr = "IN.screenPos", type = PortType::Vec4; break;
            default: return literal(want, {0, 0, 0, 0});
        }
        return convert(expr, type, want);
    }

    std::array<float, 4> inputValue(const Node& node, int index, const PortDef& port) const {
        auto it = node.values.find(index);
        std::array<float, 4> v = it != node.values.end() ? it->second : port.value;
        if (port.color)
            for (int i = 0; i < 3; ++i) v[static_cast<size_t>(i)] = srgbToLinear(std::clamp(v[static_cast<size_t>(i)], 0.0f, 1.0f));
        return v;
    }

    std::string inputExpr(const Node& node, const Resolved& res, int index) {
        if (index < 0 || index >= static_cast<int>(res.ins.size())) return "0";
        const PortType want = res.inTypes[static_cast<size_t>(index)];
        if (const Link* link = graph.linkTo(node.id, index)) {
            auto it = outExpr.find({link->fromNode, link->fromPort});
            const Resolved& src = resolved[link->fromNode];
            if (it != outExpr.end() && link->fromPort < static_cast<int>(src.outTypes.size()))
                return convert(it->second, src.outTypes[static_cast<size_t>(link->fromPort)], want);
        }
        const PortDef& port = res.ins[static_cast<size_t>(index)];
        if (port.binding != Binding::None) return bindingExpr(port.binding, want);
        if (options.liveConstants && (isVector(want) || want == PortType::Bool)) {
            const int k = liveSlot(node, index, port);
            if (k >= 0) {
                const std::string v = "meMaterial.p[" + std::to_string(k) + "]";
                switch (want) {
                    case PortType::Float: return v + ".x";
                    case PortType::Vec2: return v + ".xy";
                    case PortType::Vec3: return v + ".xyz";
                    case PortType::Bool: return "(" + v + ".x != 0.0)";
                    default: return v;
                }
            }
        }
        return literal(want, inputValue(node, index, port));
    }

    // The hidden property holding a live constant (-1 when the material block is full: literal).
    int liveSlot(const Node& node, int input, const PortDef& port) {
        const auto key = std::make_pair(node.id, input);
        if (auto it = liveSlots.find(key); it != liveSlots.end()) return it->second;
        // values inside subgraphs are literals; those typed on a subgraph node are live constants of that node
        std::pair<NodeId, int> named = key;
        if (auto alias = flat.inputs.find(key); alias != flat.inputs.end()) named = alias->second;
        else if (flat.origin.count(node.id)) return -1;
        if (properties.size() + 16 >= kMaxMaterialBytes / 16) return -1;  // keep room for textures
        ShaderProperty sp;
        sp.name = "Value (node " + std::to_string(named.first) + ")";
        sp.reference = liveReference(named.first, named.second);
        sp.type = ShaderPropertyType::Vector4;  // already linear (colors converted here)
        sp.value = inputValue(node, input, port);
        sp.exposed = false;
        const int index = static_cast<int>(properties.size());
        properties.push_back(std::move(sp));
        liveSlots[key] = index;
        return index;
    }

    void emit(NodeId id) {
        if (emitted.count(id)) return;
        if (visiting.count(id)) {
            err(id, "the graph has a loop here");
            return;
        }
        const Node* node = graph.find(id);
        if (!node) return;
        visiting.insert(id);
        Resolved& res = resolve(id);
        for (size_t i = 0; i < res.ins.size(); ++i)
            if (const Link* link = graph.linkTo(id, static_cast<int>(i))) emit(link->fromNode);
        visiting.erase(id);
        emitted.insert(id);

        const NodeDef* def = lib.find(node->type);
        if (!def) {
            err(id, "unknown node type '" + node->type + "' (a custom node whose .slang file is gone?)");
            for (size_t k = 0; k < res.outTypes.size(); ++k) outExpr[{id, static_cast<int>(k)}] = literal(res.outTypes[k], {0, 0, 0, 0});
            return;
        }
        if (def->stage == StageRule::FragmentOnly && vertex)
            err(id, def->name + " works only in the fragment stage (it is connected to the Vertex outputs)");
        if (def->stage == StageRule::VertexOnly && !vertex)
            err(id, def->name + " works only in the vertex stage (it is connected to the Fragment outputs)");

        lines.push_back("    // #node " + std::to_string(originOf(id)) + " " + def->name);
        for (size_t k = 0; k < res.outTypes.size(); ++k) {
            const PortType t = res.outTypes[k];
            if (t == PortType::Texture2D || t == PortType::Flow) continue;  // set by the node (setTextureOutput) / not a value
            const std::string name = "n" + std::to_string(id) + "_" + std::to_string(k);
            lines.push_back("    " + std::string(typeName(t)) + " " + name + " = " + literal(t, {0, 0, 0, 0}) + ";");
            outExpr[{id, static_cast<int>(k)}] = name;
        }
        Context ctx(*this, *node, *def, res);
        if (def->emit) def->emit(ctx);
        else if (!def->code.empty()) ctx.line(ctx.expand(def->code));
    }

    // The value feeding a master node input (in the current stage).
    std::string masterInput(NodeId master, int index) {
        const Node* node = graph.find(master);
        if (!node) return "0";
        Resolved& res = resolve(master);
        if (const Link* link = graph.linkTo(master, index)) emit(link->fromNode);
        return inputExpr(*node, res, index);
    }

    std::string stageBody() {
        std::string s;
        for (const std::string& l : lines) s += l + "\n";
        return s;
    }

    void beginStage(bool v) {
        vertex = v;
        emitted.clear();
        visiting.clear();
        lines.clear();
        outExpr.clear();
    }

    // Whether a relief of the graph (the node Parallax Occlusion Mapping) can cut the surface at its outline: not with the switch
    // off on the node itself.
    bool cutsSilhouettes() const {
        constexpr int kSilhouettes = 3;  // the node's input
        if (!globals.count(kReliefInclude)) return false;
        return std::any_of(graph.nodes.begin(), graph.nodes.end(), [&](const Node& n) {
            if (n.type != kReliefNode || !emitted.count(n.id)) return false;
            const auto value = n.values.find(kSilhouettes);
            return options.liveConstants || graph.linkTo(n.id, kSilhouettes) || value == n.values.end() || value->second[0] != 0.0f;
        });
    }

    // Offsets of the properties (one float4 each) and the slots of the textures.
    void layoutProperties() {
        int slots = 0;
        for (size_t i = 0; i < properties.size(); ++i) {
            properties[i].offset = static_cast<uint32_t>(i * 16);
            if (properties[i].type == ShaderPropertyType::Texture2D) properties[i].slot = slots++;
        }
        if (properties.size() * 16 > kMaxMaterialBytes)
            err(kNoNode, "too many properties (at most " + std::to_string(kMaxMaterialBytes / 16) + ")");
        if (slots > static_cast<int>(kMaxMaterialTextures))
            err(kNoNode, "too many textures (at most " + std::to_string(kMaxMaterialTextures) + " per shader)");
    }

    // Texture placeholders of node code -> the slots (after layoutProperties()).
    std::string patchTextures(std::string source) const {
        for (size_t at = source.find("meTexture@"); at != std::string::npos; at = source.find("meTexture@", at)) {
            const size_t end = source.find('@', at + 10);
            if (end == std::string::npos) break;
            const int property = std::atoi(source.substr(at + 10, end - at - 10).c_str());
            const int slot = property >= 0 && property < static_cast<int>(properties.size()) ? properties[static_cast<size_t>(property)].slot : 0;
            source.replace(at, end - at + 1, "meTexture" + std::to_string(std::max(slot, 0)));
        }
        return source;
    }

    std::string generateSource() {
        addUserProperties();
        const GraphSettings& s = graph.settings;
        const bool preview = previewNode != kNoNode;
        const NodeId vm = graph.master(true), fm = graph.master(false);
        // a subgraph compiles to an unlit preview of its first output
        const NodeId sm = graph.subgraph ? graph.subgraphOutput() : kNoNode;
        const bool lit = s.model == MaterialModel::Lit && !preview && !graph.subgraph;
        const bool fullScreen = s.model == MaterialModel::FullScreen && !preview && !graph.subgraph;
        const SurfaceType surfaceType = lit ? s.surfaceType() : SurfaceType::Standard;
        auto colorOf = [&](const std::string& expr, PortType t) {
            if (!isVector(t) && t != PortType::Bool) return std::string("float3(0, 0, 0)");
            if (t == PortType::Float || t == PortType::Bool) {
                const std::string c = convert(expr, t, PortType::Float);
                return "float3(" + c + ", " + c + ", " + c + ")";
            }
            if (t == PortType::Vec2) return "float3((" + expr + ").xy, 0)";
            return convert(expr, t, PortType::Vec3);
        };

        // --- vertex stage
        beginStage(true);
        std::string vertexOut;
        if (vm) {
            vertexOut += "    o.position = " + masterInput(vm, 0) + ";\n";
            vertexOut += "    o.normal = " + masterInput(vm, 1) + ";\n";
            vertexOut += "    o.tangent = " + masterInput(vm, 2) + ";\n";
        } else {
            vertexOut = "    o.position = IN.positionOS;\n    o.normal = IN.normalOS;\n    o.tangent = IN.tangentOS;\n";
        }
        const std::string vertexBody = stageBody() + "    // #node " + std::to_string(vm) + " Vertex\n" + vertexOut;

        // --- fragment stage
        beginStage(false);
        std::string surface;
        bool hasNormal = false;
        if (preview) {
            const Node* pn = graph.find(previewNode);
            Resolved& res = resolve(previewNode);
            std::string color = "float3(0, 0, 0)";
            if (pn && !res.outTypes.empty()) {
                emit(previewNode);
                auto it = outExpr.find({previewNode, 0});
                if (it != outExpr.end()) color = colorOf(it->second, res.outTypes[0]);
            }
            surface = "    s.baseColor = " + color + ";\n    s.alpha = 1.0;\n";
        } else if (sm) {
            Resolved& res = resolve(sm);
            const std::string color = res.inTypes.empty() ? std::string("float3(0, 0, 0)") : colorOf(masterInput(sm, 0), res.inTypes[0]);
            surface = "    s.baseColor = " + color + ";\n    s.alpha = 1.0;\n";
        } else if (fm) {
            // fragment master inputs: 0 Base Color, 1 Normal, 2 Metallic, 3 Smoothness, 4 Emission,
            // 5 Ambient Occlusion, 6 Alpha, 7 Alpha Clip Threshold, then those of the surface types (kSurfaceInputs)
            surface += "    s.baseColor = " + masterInput(fm, 0) + ";\n";
            if (lit) {
                hasNormal = graph.linkTo(fm, 1) != nullptr;
                if (hasNormal) surface += "    s.normal = " + masterInput(fm, 1) + ";\n";
                surface += "    s.metallic = " + masterInput(fm, 2) + ";\n";
                surface += "    s.smoothness = " + masterInput(fm, 3) + ";\n";
                surface += "    s.emission = " + masterInput(fm, 4) + ";\n";
                surface += "    s.occlusion = " + masterInput(fm, 5) + ";\n";
                for (int i = 0; i < static_cast<int>(std::size(kSurfaceInputs)); ++i)
                    if (kSurfaceInputs[i].type == surfaceType)
                        surface += std::string("    s.") + kSurfaceInputs[i].field + " = " + masterInput(fm, kFirstSurfaceInput + i) + ";\n";
            }
            surface += "    s.alpha = " + masterInput(fm, 6) + ";\n";
            surface += "    s.alphaClip = " + masterInput(fm, 7) + ";\n";
        }
        const std::string fragmentBody = stageBody() + "    // #node " + std::to_string(preview ? originOf(previewNode) : sm ? sm : fm) + " Fragment\n" + surface;

        // --- where the material's textures are in the renderer's texture table (ME_TEXTURE_TABLE=1: one draw then covers
        // materials with different textures); left out when the block has no room, the shader then has no such stages
        int textureIndices = -1;
        const size_t textures = static_cast<size_t>(
            std::count_if(properties.begin(), properties.end(), [](const ShaderProperty& p) { return p.type == ShaderPropertyType::Texture2D; }));
        if (!fullScreen && textures > 0 && textures <= kMaxMaterialTextures && (properties.size() + (textures + 3) / 4 + 1) * 16 <= kMaxMaterialBytes) {
            textureIndices = static_cast<int>(properties.size());
            for (size_t i = 0; i < (textures + 3) / 4; ++i) {
                ShaderProperty sp;
                sp.name = "Texture indices " + std::to_string(i);
                sp.reference = kTextureIndicesReference + std::to_string(i);
                sp.type = ShaderPropertyType::Vector4;
                sp.exposed = false;
                properties.push_back(std::move(sp));
            }
        }

        // --- per-entity values (MaterialValues component): the renderer writes the material's handle
        // into a hidden property, which tells the values of the material apart from another material's
        int materialId = -1;
        if (!fullScreen) {
            ShaderProperty sp;
            sp.name = "Material id";
            sp.reference = kMaterialIdReference;
            sp.type = ShaderPropertyType::Vector4;
            sp.exposed = false;
            materialId = static_cast<int>(properties.size());
            properties.push_back(std::move(sp));
        }

        // --- properties: one float4 each; texture slots in order
        layoutProperties();

        std::ostringstream src;
        src << "// Generated by the Multi Engine shader graph from \"" << options.name << "\" - do not edit.\n";
        src << "#define ME_UNLIT " << (lit ? 0 : 1) << "\n";
        src << "#define ME_ALPHA_CLIP " << (s.alphaClip && !preview ? 1 : 0) << "\n";
        src << "#define ME_TRANSPARENT " << (s.isTransparent() && !preview ? 1 : 0) << "\n";
        src << "#define ME_PREMULTIPLY " << (s.isTransparent() && s.blend == BlendMode::Premultiply && !preview ? 1 : 0) << "\n";
        src << "#define ME_TWO_SIDED " << (s.cull == CullMode::Off ? 1 : 0) << "\n";
        src << "#define ME_HAS_NORMAL " << (hasNormal ? 1 : 0) << "\n";
        src << "#define ME_NORMAL_SPACE " << static_cast<int>(s.normalSpace) << "\n";
        if (surfaceType != SurfaceType::Standard) src << "#define ME_SURFACE_TYPE " << static_cast<int>(surfaceType) << "\n";
        if (globals.count(kReliefInclude)) src << "#define ME_RELIEF 1\n";
        src << "#define ME_FULLSCREEN " << (fullScreen ? 1 : 0) << "\n";
        src << "#include \"me_core.slang\"\n#include \"me_lighting.slang\"\n";
        if (fullScreen) src << "#include \"me_fullscreen.slang\"\n";
        src << "#include \"me_nodes.slang\"\n\n";
        src << "struct MEMaterial\n{\n    float4 p[" << std::max<size_t>(1, properties.size()) << "];\n};\n";
        src << "[[vk::binding(1, 0)]] ConstantBuffer<MEMaterial> meMaterial;\n";
        if (materialId >= 0) {
            // Property reads go through meProperty(): the block of the instance's material, or an entity's own copy of it
            // (component MaterialValues), is in meObjectData (me_core.slang), selected per instance by me_graph_main.slang.
            src << "#define ME_MATERIAL_OVERRIDES 1\n#define ME_MATERIAL_ID " << materialId
                << "u\n"
                   "static uint meMaterialOverride = 0u;  // first float4 of this instance's values + 1 (0: meMaterial)\n"
                   "void meSelectMaterialOverride(float first)\n{\n"
                   "    uint o = uint(first);\n"
                   "    // only values of the material being drawn (a renderer feature may draw the entity with another one);\n"
                   "    // a draw of several materials says so with an id below 0\n"
                   "    float4 id = meObjectData[max(o, 1u) - 1u + ME_MATERIAL_ID];\n"
                   "    float drawn = meMaterial.p[ME_MATERIAL_ID].x;\n"
                   "    meMaterialOverride = o != 0u && (drawn < 0.0 || id.x == drawn) ? o : 0u;\n}\n"
                   "float4 meProperty(uint k)\n{\n"
                   "    float4 own = meObjectData[max(meMaterialOverride, 1u) - 1u + k];\n"
                   "    return meMaterialOverride != 0u ? own : meMaterial.p[k];\n}\n";
        }
        if (textureIndices >= 0) {
            src << "#ifdef ME_TEXTURE_TABLE  // the textures of every material in one table (Full tier)\n"
                   "[[vk::binding(0, 3)]] Sampler2D meTextures[];\n";
            for (const ShaderProperty& p : properties)
                if (p.type == ShaderPropertyType::Texture2D)
                    src << "#define meTexture" << p.slot << " meTextures[NonUniformResourceIndex(uint(meProperty(" << textureIndices + p.slot / 4 << "u)."
                        << "xyzw"[p.slot % 4] << "))]\n";
            src << "#else\n";
        }
        for (const ShaderProperty& p : properties)
            if (p.type == ShaderPropertyType::Texture2D)
                src << "[[vk::binding(" << p.slot << ", 1)]] Sampler2D meTexture" << p.slot << ";  // " << p.reference << "\n";
        if (textureIndices >= 0) src << "#endif\n";
        src << "\n";
        for (const std::string& key : globalOrder) src << globals[key] << "\n";
        src << "struct SGVertexOut\n{\n    float3 position;\n    float3 normal;\n    float3 tangent;\n};\n\n";
        src << "SGVertexOut sgVertex(MEGraphInput IN)\n{\n    SGVertexOut o;\n" << vertexBody << "    return o;\n}\n\n";
        src << "struct SGSurface\n{\n    float3 baseColor;\n    float3 normal;\n    float metallic;\n    float smoothness;\n    float3 emission;\n"
               "    float occlusion;\n    float alpha;\n    float alphaClip;\n";
        if (surfaceType != SurfaceType::Standard)  // what MESurfaceType in me_surface_types.slang is filled from
            src << "    float coat;\n    float coatSmoothness;\n    float3 sheenColor;\n    float sheenRoughness;\n    float subsurface;\n"
                   "    float3 subsurfaceColor;\n    float thickness;\n    float translucency;\n    float3 translucencyColor;\n    float transmission;\n"
                   "    float ior;\n    float depth;\n    float3 absorptionColor;\n    float absorptionDistance;\n";
        src << "};\n\n";
        src << "SGSurface sgSurface(MEGraphInput IN)\n{\n    SGSurface s;\n    s.baseColor = float3(0.5, 0.5, 0.5);\n    s.normal = float3(0, 0, 1);\n"
               "    s.metallic = 0.0;\n    s.smoothness = 0.5;\n    s.emission = float3(0, 0, 0);\n    s.occlusion = 1.0;\n    s.alpha = 1.0;\n"
               "    s.alphaClip = 0.5;\n";
        if (surfaceType != SurfaceType::Standard)  // nothing added (those of this type are set below)
            src << "    s.coat = 0.0;\n    s.coatSmoothness = 1.0;\n    s.sheenColor = float3(0, 0, 0);\n    s.sheenRoughness = 0.5;\n    s.subsurface = 0.0;\n"
                   "    s.subsurfaceColor = float3(0, 0, 0);\n    s.thickness = 1.0;\n    s.translucency = 0.0;\n    s.translucencyColor = float3(0, 0, 0);\n"
                   "    s.transmission = 0.0;\n    s.ior = 1.5;\n    s.depth = 0.0;\n    s.absorptionColor = float3(1, 1, 1);\n    s.absorptionDistance = 0.0;\n";
        src << fragmentBody << "    return s;\n}\n\n";
        src << (fullScreen ? "#include \"me_fullscreen_main.slang\"\n" : "#include \"me_graph_main.slang\"\n");
        std::string out = src.str();
        if (materialId >= 0) out = std::regex_replace(out, std::regex(R"(meMaterial\.p\[(\d+)\])"), "meProperty($1)");
        return out;
    }
};

namespace {

bool Context::vertexStage() const { return gen_.vertex; }
std::string Context::input(int index) const { return gen_.inputExpr(node_, res_, index); }
bool Context::connected(int index) const { return gen_.graph.linkTo(node_.id, index) != nullptr; }
std::string Context::output(int index) const {
    auto it = gen_.outExpr.find({node_.id, index});
    return it != gen_.outExpr.end() ? it->second : "n" + std::to_string(node_.id) + "_" + std::to_string(index);
}
void Context::line(const std::string& code) {
    std::istringstream in(code);
    std::string l;
    while (std::getline(in, l)) gen_.lines.push_back("    " + l);
}
void Context::global(const std::string& key, const std::string& code) {
    if (gen_.globals.count(key)) return;
    gen_.globals[key] = code;
    gen_.globalOrder.push_back(key);
}
void Context::error(const std::string& message) { gen_.err(node_.id, message); }
const Graph& Context::graph() const { return gen_.graph; }
std::string Context::assetPath(uint64_t asset) const {
    if (!gen_.options.assetPath || asset == 0) return {};
    std::string p = gen_.options.assetPath(asset).generic_string();
    return p;
}
int Context::propertyIndex(const std::string& propertyId) const {
    auto it = gen_.propertyById.find(propertyId);
    return it == gen_.propertyById.end() ? -1 : it->second;
}
void Context::setTextureOutput(int outputIndex, int propertyIndex) { gen_.outExpr[{node_.id, outputIndex}] = "#" + std::to_string(propertyIndex); }

int Context::textureProperty(int inputIndex) const {
    if (const Link* link = gen_.graph.linkTo(node_.id, inputIndex)) {
        auto it = gen_.outExpr.find({link->fromNode, link->fromPort});
        if (it != gen_.outExpr.end() && !it->second.empty() && it->second[0] == '#') return std::atoi(it->second.c_str() + 1);
    }
    return gen_.inlineTexture(node_, inputIndex);
}
// Slots are assigned after all nodes ran: refer to the property, patched into the slot below.
std::string Context::texture(int inputIndex) const { return "meTexture@" + std::to_string(textureProperty(inputIndex)) + "@"; }
std::string Context::texel(int inputIndex) const { return "meMaterial.p[" + std::to_string(textureProperty(inputIndex)) + "]"; }

std::string Context::expand(const std::string& code) const {
    std::string outText;
    outText.reserve(code.size() + 64);
    for (size_t i = 0; i < code.size();) {
        if (code[i] != '$') {
            outText += code[i++];
            continue;
        }
        size_t j = i + 1;
        while (j < code.size() && std::isalpha(static_cast<unsigned char>(code[j]))) ++j;
        const std::string word = code.substr(i + 1, j - i - 1);
        size_t k = j;
        while (k < code.size() && std::isdigit(static_cast<unsigned char>(code[k]))) ++k;
        const bool hasNumber = k > j;
        const int number = hasNumber ? std::atoi(code.substr(j, k - j).c_str()) : 0;
        if (word == "i" && hasNumber) outText += "(" + input(number) + ")", i = k;
        else if (word == "o" && hasNumber) outText += output(number), i = k;
        else if (word == "texel" && hasNumber) outText += texel(number), i = k;
        else if (word == "tex" && hasNumber) outText += texture(number), i = k;
        else if (word == "T") outText += typeName(outputType(0)), i = j;
        else if (word == "N") outText += unique(), i = j;
        else if (word == "IN") outText += "IN", i = j;
        else if (word == "VS") outText += vertexStage() ? "1" : "0", i = j;
        else if (word.size() > 1 && word[0] == 'c') outText += std::to_string(choice(word.substr(1))), i = j;
        else outText += code[i++];
    }
    return outText;
}

}  // namespace

// ------------------------------------------------------------------------------------ helpers

std::string floatLiteral(float v) {
    if (!std::isfinite(v)) v = 0.0f;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.9g", static_cast<double>(v));
    std::string s = buf;
    if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
    return s;
}

std::string liveReference(NodeId node, int input) { return "_Live" + std::to_string(node) + "_" + std::to_string(input); }

bool parseLiveReference(const std::string& reference, NodeId& node, int& input) {
    if (reference.rfind("_Live", 0) != 0) return false;
    const size_t sep = reference.find('_', 5);
    if (sep == std::string::npos) return false;
    try {
        node = static_cast<NodeId>(std::stoul(reference.substr(5, sep - 5)));
        input = std::stoi(reference.substr(sep + 1));
    } catch (...) {
        return false;
    }
    return true;
}

bool liveConstantValue(const Graph& graph, NodeId nodeId, int input, std::array<float, 4>& out) {
    const Node* node = graph.find(nodeId);
    if (!node || input < 0) return false;
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(*node, ins, outs, &graph);
    if (input >= static_cast<int>(ins.size())) return false;
    const PortDef& port = ins[static_cast<size_t>(input)];
    auto it = node->values.find(input);
    out = it != node->values.end() ? it->second : port.value;
    if (port.color)
        for (int i = 0; i < 3; ++i) out[static_cast<size_t>(i)] = srgbToLinear(std::clamp(out[static_cast<size_t>(i)], 0.0f, 1.0f));
    return true;
}

MaterialFile livePreviewValues(const Graph& graph, const CompiledShader& shader) {
    MaterialFile m;
    for (const ShaderProperty& p : shader.properties) {
        NodeId node = kNoNode;
        int input = 0;
        if (parseLiveReference(p.reference, node, input)) {
            std::array<float, 4> v;
            if (liveConstantValue(graph, node, input, v)) m.values[p.reference] = v;
        } else if (p.reference.rfind("_Tex", 0) == 0) {  // a texture picked on a node: _Tex<node>_<input>
            const size_t sep = p.reference.find('_', 4);
            if (sep == std::string::npos) continue;
            const Node* n = graph.find(static_cast<NodeId>(std::strtoul(p.reference.c_str() + 4, nullptr, 10)));
            if (!n) continue;
            auto t = n->textures.find(std::atoi(p.reference.c_str() + sep + 1));
            m.textures[p.reference] = t != n->textures.end() ? t->second : 0;
        } else {
            for (const Property& gp : graph.properties)
                if (gp.reference == p.reference) {
                    if (gp.type == ShaderPropertyType::Texture2D) m.textures[p.reference] = gp.texture;
                    else m.values[p.reference] = gp.value;
                }
        }
    }
    return m;
}

std::string literal(PortType type, const std::array<float, 4>& v) {
    switch (type) {
        case PortType::Float: return floatLiteral(v[0]);
        case PortType::Bool: return v[0] != 0.0f ? "true" : "false";
        case PortType::Vec2: return "float2(" + floatLiteral(v[0]) + ", " + floatLiteral(v[1]) + ")";
        case PortType::Vec3: return "float3(" + floatLiteral(v[0]) + ", " + floatLiteral(v[1]) + ", " + floatLiteral(v[2]) + ")";
        case PortType::Vec4:
            return "float4(" + floatLiteral(v[0]) + ", " + floatLiteral(v[1]) + ", " + floatLiteral(v[2]) + ", " + floatLiteral(v[3]) + ")";
        case PortType::Mat2: return "float2x2(1, 0, 0, 1)";
        case PortType::Mat3: return "float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1)";
        case PortType::Mat4:
        case PortType::DynamicMatrix: return "float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)";
        default: return "0";
    }
}

std::string convert(const std::string& expr, PortType from, PortType to) {
    if (from == to || to == PortType::Texture2D) return expr;
    if (to == PortType::Bool) {
        if (from == PortType::Float) return "((" + expr + ") != 0.0)";
        if (isVector(from)) return "((" + expr + ").x != 0.0)";
        return "false";
    }
    if (from == PortType::Bool) {
        const std::string f = "((" + expr + ") ? 1.0 : 0.0)";
        return to == PortType::Float ? f : "((" + std::string(typeName(to)) + ")" + f + ")";
    }
    if (isMatrix(from) && isMatrix(to)) {
        const int a = matrixSize(from), b = matrixSize(to);
        if (b < a) return "((" + std::string(typeName(to)) + ")(" + expr + "))";
        // grow: identity in the new rows / columns
        if (a == 2 && b == 3) return "meMat2To3(" + expr + ")";
        if (a == 2 && b == 4) return "meMat3To4(meMat2To3(" + expr + "))";
        return "meMat3To4(" + expr + ")";
    }
    if (!isVector(from) || !isVector(to)) return literal(to, {0, 0, 0, 0});
    const int a = components(from), b = components(to);
    if (a == 1) return "((" + std::string(typeName(to)) + ")(" + expr + "))";  // splat
    static const char* swizzles[] = {"", "x", "xy", "xyz", "xyzw"};
    if (b < a) return "(" + expr + ")." + swizzles[b];
    std::string r = std::string(typeName(to)) + "(" + expr;
    for (int i = a; i < b; ++i) r += ", 0";
    return r + ")";
}

NodeId CodeGenResult::nodeAtLine(int line) const {
    NodeId best = kNoNode;
    for (const auto& [l, node] : nodeLines)
        if (l <= line) best = node;
    return best;
}

// ------------------------------------------------------------------------------------ NodeEmitter

NodeEmitter::NodeEmitter(const Graph& graph, const CodeGenOptions& options) : g_(std::make_unique<Generator>(graph, options)) { g_->addUserProperties(); }
NodeEmitter::~NodeEmitter() = default;
void NodeEmitter::beginStage(bool noDerivatives) { g_->beginStage(noDerivatives); }
void NodeEmitter::beginScope() {
    g_->emitted.clear();
    g_->visiting.clear();
    g_->outExpr.clear();
}
void NodeEmitter::emit(NodeId node) { g_->emit(node); }
std::string NodeEmitter::input(NodeId node, int index) {
    const Node* n = g_->graph.find(node);
    if (!n) return "0";
    Resolved& res = g_->resolve(node);
    if (const Link* link = g_->graph.linkTo(node, index)) g_->emit(link->fromNode);
    return g_->inputExpr(*n, res, index);
}
PortType NodeEmitter::inputType(NodeId node, int index) {
    Resolved& res = g_->resolve(node);
    return index >= 0 && index < static_cast<int>(res.inTypes.size()) ? res.inTypes[static_cast<size_t>(index)] : PortType::Float;
}
int NodeEmitter::textureInput(NodeId node, int index) {
    const Node* n = g_->graph.find(node);
    const NodeDef* def = n ? g_->lib.find(n->type) : nullptr;
    if (!n || !def) return -1;
    Resolved& res = g_->resolve(node);
    if (const Link* link = g_->graph.linkTo(node, index)) g_->emit(link->fromNode);
    Context ctx(*g_, *n, *def, res);
    return ctx.textureInput(index);
}
std::string NodeEmitter::textureName(int property) const { return "meTexture@" + std::to_string(property) + "@"; }
void NodeEmitter::line(const std::string& code) { g_->lines.push_back(code); }
std::string NodeEmitter::takeLines() {
    std::string s = g_->stageBody();
    g_->lines.clear();
    return s;
}
std::string NodeEmitter::globals() const {
    std::string s;
    for (const std::string& key : g_->globalOrder) s += g_->globals.at(key) + "\n";
    return s;
}
std::vector<ShaderProperty>& NodeEmitter::properties() { return g_->properties; }
int NodeEmitter::propertyIndex(const std::string& id) const {
    auto it = g_->propertyById.find(id);
    return it == g_->propertyById.end() ? -1 : it->second;
}
void NodeEmitter::layoutProperties() { g_->layoutProperties(); }
std::string NodeEmitter::finish(std::string source) const { return g_->patchTextures(std::move(source)); }
const std::vector<CodeGenError>& NodeEmitter::errors() const { return g_->result.errors; }
void NodeEmitter::error(NodeId node, const std::string& message) { g_->err(node, message); }

CodeGenResult generate(const Graph& graph, const CodeGenOptions& options) {
    Generator gen(graph, options);
    std::string source = gen.patchTextures(gen.generateSource());
    CodeGenResult& r = gen.result;
    r.source = std::move(source);
    // where each node's code starts (compile errors -> nodes)
    {
        std::istringstream in(r.source);
        std::string l;
        int number = 0;
        while (std::getline(in, l)) {
            ++number;
            const size_t at = l.find("// #node ");
            if (at != std::string::npos) r.nodeLines.push_back({number, static_cast<NodeId>(std::strtoul(l.c_str() + at + 9, nullptr, 10))});
        }
    }
    CompiledShader& sh = r.shader;
    sh.name = options.name;
    const GraphSettings& s = graph.settings;
    const bool preview = options.previewNode != kNoNode;
    sh.state.surface = preview || graph.subgraph ? SurfaceType::Standard : s.surfaceType();
    sh.state.transparent = s.isTransparent() && !preview;
    sh.state.blend = s.glass() && s.blend != BlendMode::Premultiply ? BlendMode::Alpha : s.blend;  // (it holds what is behind it already)
    sh.state.cull = s.cull;
    sh.state.depthWrite = s.depthWrite == 1 || (s.depthWrite == 0 && !sh.state.transparent);
    sh.state.depthTest = s.depthTest;
    sh.state.alphaClip = s.alphaClip;
    sh.state.silhouettes = gen.cutsSilhouettes();
    sh.state.queue = s.queue;
    // a connected vertex position may change every frame (wind, waves): shadow caching must not trust it
    const NodeId vertexMaster = graph.master(true);
    sh.state.vertexOffset = vertexMaster != kNoNode && graph.linkTo(vertexMaster, 0) != nullptr;
    sh.state.fullScreen = s.model == MaterialModel::FullScreen && !preview;
    if (sh.state.fullScreen) {
        sh.state.depthWrite = false;
        sh.state.cull = CullMode::Off;
        sh.state.alphaClip = false;
        sh.state.silhouettes = false;
        sh.state.vertexOffset = false;
    }
    sh.state.instancedMaterials = !sh.state.fullScreen;
    sh.state.bindPose = r.source.find("IN.bindPositionOS") != std::string::npos || r.source.find("IN.bindNormalOS") != std::string::npos;
    sh.properties = gen.properties;
    sh.uniformBytes = static_cast<uint32_t>(std::max<size_t>(1, gen.properties.size()) * 16);
    sh.textureCount = 0;
    for (const ShaderProperty& p : gen.properties)
        if (p.type == ShaderPropertyType::Texture2D) ++sh.textureCount;
    return r;
}

}  // namespace me::shadergraph

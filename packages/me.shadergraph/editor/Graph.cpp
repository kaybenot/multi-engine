#include "Graph.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <random>
#include <unordered_set>

#include "NodeLibrary.h"

namespace me::shadergraph {
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

const char* const kPropertyTypes[] = {"float", "vector2", "vector3", "vector4", "color", "int", "bool", "texture2d"};
const char* const kTextureDefaults[] = {"white", "black", "gray", "normal"};
const char* const kFilters[] = {"point", "linear", "trilinear"};
const char* const kWraps[] = {"repeat", "clamp", "mirror"};
const char* const kBlends[] = {"alpha", "premultiply", "additive", "multiply"};
const char* const kCulls[] = {"back", "front", "off"};
const char* const kDepthTests[] = {"lessEqual", "less", "equal", "greaterEqual", "greater", "notEqual", "always", "never"};
const char* const kModels[] = {"lit", "unlit", "fullscreen"};
const char* const kNormalSpaces[] = {"tangent", "object", "world"};
const char* const kSurfaces[] = {"standard", "skin", "leaves", "clearCoat", "cloth", "glass"};

template <class E, size_t N>
E enumFrom(const json& j, const char* key, const char* const (&names)[N], E fallback) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return fallback;
    const std::string s = it->get<std::string>();
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return static_cast<E>(i);
    return fallback;
}
template <class E, size_t N>
const char* enumName(E value, const char* const (&names)[N]) {
    size_t i = static_cast<size_t>(value);
    return i < N ? names[i] : names[0];
}

std::array<float, 4> toArray(const json& j) {
    std::array<float, 4> v{0, 0, 0, 0};
    if (j.is_number()) v[0] = j.get<float>();
    if (j.is_array())
        for (size_t i = 0; i < 4 && i < j.size(); ++i)
            if (j[i].is_number()) v[i] = j[i].get<float>();
    return v;
}

std::string idToHex(uint64_t id) {
    char buf[17];
    static const char* digits = "0123456789abcdef";
    for (int i = 15; i >= 0; --i) {
        buf[i] = digits[id & 15];
        id >>= 4;
    }
    buf[16] = 0;
    return buf;
}
uint64_t hexToId(const std::string& s) {
    uint64_t v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = (v << 4) | static_cast<uint64_t>(d);
    }
    return v;
}

}  // namespace

const char* portTypeId(PortType t) {
    switch (t) {
        case PortType::Float: return "float";
        case PortType::Vec2: return "vector2";
        case PortType::Vec3: return "vector3";
        case PortType::Vec4: return "vector4";
        case PortType::Bool: return "bool";
        case PortType::Texture2D: return "texture2d";
        default: return "float";
    }
}

PortType portTypeFromId(const std::string& id, PortType fallback) {
    for (PortType t : {PortType::Float, PortType::Vec2, PortType::Vec3, PortType::Vec4, PortType::Bool, PortType::Texture2D})
        if (id == portTypeId(t)) return t;
    return fallback;
}

const char* typeName(PortType t) {
    switch (t) {
        case PortType::Float: return "float";
        case PortType::Vec2: return "float2";
        case PortType::Vec3: return "float3";
        case PortType::Vec4: return "float4";
        case PortType::Bool: return "bool";
        case PortType::Mat2: return "float2x2";
        case PortType::Mat3: return "float3x3";
        case PortType::Mat4: return "float4x4";
        case PortType::Texture2D: return "Sampler2D";
        case PortType::DynamicMatrix: return "float4x4";
        default: return "float4";
    }
}

const char* typeLabel(PortType t) {
    switch (t) {
        case PortType::Float: return "Float";
        case PortType::Vec2: return "Vector 2";
        case PortType::Vec3: return "Vector 3";
        case PortType::Vec4: return "Vector 4";
        case PortType::Bool: return "Boolean";
        case PortType::Mat2: return "Matrix 2";
        case PortType::Mat3: return "Matrix 3";
        case PortType::Mat4: return "Matrix 4";
        case PortType::Texture2D: return "Texture 2D";
        case PortType::Dynamic: return "Dynamic Vector";
        case PortType::DynamicMatrix: return "Dynamic Matrix";
        case PortType::Flow: return "Flow";
    }
    return "?";
}

bool canConnect(PortType from, PortType to) {
    if (from == PortType::Texture2D || to == PortType::Texture2D || from == PortType::Flow || to == PortType::Flow) return from == to;
    const bool fromMatrix = isMatrix(from) || from == PortType::DynamicMatrix;
    const bool toMatrix = isMatrix(to) || to == PortType::DynamicMatrix;
    return fromMatrix == toMatrix;
}

// ------------------------------------------------------------------------------------ Graph

Node* Graph::find(NodeId id) {
    for (Node& n : nodes)
        if (n.id == id) return &n;
    return nullptr;
}
const Node* Graph::find(NodeId id) const {
    for (const Node& n : nodes)
        if (n.id == id) return &n;
    return nullptr;
}
const Property* Graph::findProperty(const std::string& id) const {
    for (const Property& p : properties)
        if (p.id == id) return &p;
    return nullptr;
}
Property* Graph::findProperty(const std::string& id) {
    for (Property& p : properties)
        if (p.id == id) return &p;
    return nullptr;
}

const Link* Graph::linkTo(NodeId node, int input) const {
    for (const Link& l : links)
        if (l.toNode == node && l.toPort == input) return &l;
    return nullptr;
}

NodeId Graph::add(const std::string& type, float x, float y) {
    Node n;
    n.id = nextId++;
    n.type = type;
    n.x = x;
    n.y = y;
    if (const NodeDef* def = NodeLibrary::instance().find(type)) {
        for (const OptionDef& o : def->options) {
            if (o.choices.empty()) n.texts[o.name] = o.defaultText;
            else n.choices[o.name] = o.defaultChoice;
        }
        std::vector<PortDef> ins, outs;
        NodeLibrary::instance().portsOf(n, ins, outs, this);
        for (size_t i = 0; i < ins.size(); ++i)
            if (ins[i].type != PortType::Texture2D) n.values[static_cast<int>(i)] = ins[i].value;
    }
    nodes.push_back(std::move(n));
    return nodes.back().id;
}

void Graph::remove(NodeId id) {
    links.erase(std::remove_if(links.begin(), links.end(), [&](const Link& l) { return l.fromNode == id || l.toNode == id; }), links.end());
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.id == id; }), nodes.end());
}

void Graph::disconnectInput(NodeId node, int input) {
    links.erase(std::remove_if(links.begin(), links.end(), [&](const Link& l) { return l.toNode == node && l.toPort == input; }), links.end());
}

bool Graph::reaches(NodeId from, NodeId to) const {
    std::vector<NodeId> stack{from};
    std::unordered_set<NodeId> seen;
    while (!stack.empty()) {
        NodeId n = stack.back();
        stack.pop_back();
        if (n == to) return true;
        if (!seen.insert(n).second) continue;
        for (const Link& l : links)
            if (l.fromNode == n) stack.push_back(l.toNode);
    }
    return false;
}

bool Graph::connect(NodeId from, int output, NodeId to, int input, std::string* why) {
    const Node* a = find(from);
    const Node* b = find(to);
    if (!a || !b || from == to) return false;
    std::vector<PortDef> aIn, aOut, bIn, bOut;
    NodeLibrary::instance().portsOf(*a, aIn, aOut, this);
    NodeLibrary::instance().portsOf(*b, bIn, bOut, this);
    if (output < 0 || output >= static_cast<int>(aOut.size()) || input < 0 || input >= static_cast<int>(bIn.size())) return false;
    if (!canConnect(aOut[static_cast<size_t>(output)].type, bIn[static_cast<size_t>(input)].type)) {
        if (why) *why = std::string(typeLabel(aOut[static_cast<size_t>(output)].type)) + " cannot connect to " + typeLabel(bIn[static_cast<size_t>(input)].type);
        return false;
    }
    if (reaches(to, from)) {
        if (why) *why = "that would make a loop";
        return false;
    }
    disconnectInput(to, input);
    links.push_back({from, output, to, input});
    return true;
}

NodeId Graph::master(bool vertex) const {
    const char* type = vertex ? "master.vertex" : "master.fragment";
    for (const Node& n : nodes)
        if (n.type == type) return n.id;
    return kNoNode;
}

NodeId Graph::subgraphOutput() const {
    for (const Node& n : nodes)
        if (n.type == "master.subgraph") return n.id;
    return kNoNode;
}

std::string Graph::uniqueReference(const std::string& base) const {
    std::string ref = base.empty() ? std::string("_Property") : base;
    auto taken = [&](const std::string& r) {
        return std::any_of(properties.begin(), properties.end(), [&](const Property& p) { return p.reference == r; });
    };
    if (!taken(ref)) return ref;
    for (int i = 1;; ++i)
        if (!taken(ref + std::to_string(i))) return ref + std::to_string(i);
}

std::string Graph::newPropertyId() const {
    static std::mt19937_64 rng{std::random_device{}()};
    for (;;) {
        std::string id = idToHex(rng()).substr(0, 8);
        if (!findProperty(id)) return id;
    }
}

std::string referenceFromName(const std::string& name) {
    std::string ref = "_";
    bool upper = true;
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            ref += upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
            upper = false;
        } else {
            upper = true;
        }
    }
    return ref.size() > 1 ? ref : "_Property";
}

Graph makeDefaultSubgraph() {
    Graph g;
    g.subgraph = true;
    g.outputs = {{"Out", PortType::Vec3}};
    Property p;
    p.id = g.newPropertyId();
    p.name = "In";
    p.reference = "_In";
    p.type = ShaderPropertyType::Vector3;
    g.properties.push_back(p);
    const NodeId input = g.add("property", 0, 0);
    g.find(input)->texts["Property"] = p.id;
    const NodeId output = g.add("master.subgraph", 300, 0);
    g.connect(input, 0, output, 0);
    g.viewX = -60;
    g.viewY = -120;
    return g;
}

Graph makeDefaultGraph(MaterialModel model) {
    Graph g;
    g.settings.model = model;
    g.add("master.vertex", 300, -40);
    const NodeId fragment = g.add("master.fragment", 300, 160);
    if (model == MaterialModel::FullScreen) {
        // the image unchanged: a starting point for an effect
        const NodeId source = g.add("input.blitsource", 0, 160);
        g.connect(source, 1, fragment, 0);
    }
    g.viewX = -60;
    g.viewY = -120;
    return g;
}

// ------------------------------------------------------------------------------------ JSON

json toJson(const Graph& g) {
    json j;
    j["version"] = 1;
    const GraphSettings& s = g.settings;
    j["settings"] = {{"model", enumName(s.model, kModels)},
                     {"transparent", s.transparent},
                     {"blend", enumName(s.blend, kBlends)},
                     {"cull", enumName(s.cull, kCulls)},
                     {"depthWrite", s.depthWrite == 1 ? "on" : s.depthWrite == 2 ? "off" : "auto"},
                     {"depthTest", enumName(s.depthTest, kDepthTests)},
                     {"alphaClip", s.alphaClip},
                     {"normalSpace", enumName(s.normalSpace, kNormalSpaces)},
                     {"queue", s.queue}};
    if (s.surface != SurfaceType::Standard) j["settings"]["surface"] = enumName(s.surface, kSurfaces);
    json props = json::array();
    for (const Property& p : g.properties) {
        json pj = {{"id", p.id},         {"name", p.name},       {"reference", p.reference}, {"type", enumName(p.type, kPropertyTypes)},
                   {"value", p.value},   {"hdr", p.hdr},         {"slider", p.slider},       {"min", p.rangeMin},
                   {"max", p.rangeMax},  {"exposed", p.exposed}};
        if (p.type == ShaderPropertyType::Texture2D) {
            pj["texture"] = idToHex(p.texture);
            pj["default"] = enumName(p.textureDefault, kTextureDefaults);
            pj["filter"] = enumName(p.filter, kFilters);
            pj["wrap"] = enumName(p.wrap, kWraps);
        }
        props.push_back(std::move(pj));
    }
    j["properties"] = std::move(props);
    if (g.subgraph) {
        json outs = json::array();
        for (const SubgraphOutput& o : g.outputs) outs.push_back({{"name", o.name}, {"type", portTypeId(o.type)}});
        j["subgraph"] = {{"outputs", std::move(outs)}};
    }
    json nodes = json::array();
    for (const Node& n : g.nodes) {
        json nj = {{"id", n.id}, {"type", n.type}, {"pos", {n.x, n.y}}};
        json values = json::object();
        for (const auto& [i, v] : n.values) values[std::to_string(i)] = v;
        if (!values.empty()) nj["values"] = std::move(values);
        json textures = json::object();
        for (const auto& [i, id] : n.textures)
            if (id) textures[std::to_string(i)] = idToHex(id);
        if (!textures.empty()) nj["textures"] = std::move(textures);
        json options = json::object();
        for (const auto& [k, v] : n.choices) options[k] = v;
        for (const auto& [k, v] : n.texts) options[k] = v;
        if (!options.empty()) nj["options"] = std::move(options);
        if (n.collapsed) nj["collapsed"] = true;
        if (n.preview) nj["preview"] = true;
        nodes.push_back(std::move(nj));
    }
    j["nodes"] = std::move(nodes);
    json links = json::array();
    for (const Link& l : g.links) links.push_back({l.fromNode, l.fromPort, l.toNode, l.toPort});
    j["links"] = std::move(links);
    json notes = json::array();
    for (const Note& n : g.notes) notes.push_back({{"id", n.id}, {"rect", {n.x, n.y, n.w, n.h}}, {"text", n.text}});
    if (!notes.empty()) j["notes"] = std::move(notes);
    j["view"] = {g.viewX, g.viewY, g.zoom};
    return j;
}

bool fromJson(const json& j, Graph& g, std::string* error) {
    if (!j.is_object()) {
        if (error) *error = "not a shader graph";
        return false;
    }
    // a file saved as shadergraph_create answers ({"path": ..., "graph": {...}}): the graph inside
    if (!j.contains("nodes") && j.contains("graph") && j["graph"].is_object()) return fromJson(j["graph"], g, error);
    g = Graph{};
    const json s = j.value("settings", json::object());
    g.settings.model = enumFrom(s, "model", kModels, MaterialModel::Lit);
    g.settings.transparent = s.value("transparent", false);
    g.settings.blend = enumFrom(s, "blend", kBlends, BlendMode::Alpha);
    g.settings.cull = enumFrom(s, "cull", kCulls, CullMode::Back);
    const std::string dw = s.value("depthWrite", "auto");
    g.settings.depthWrite = dw == "on" ? 1 : dw == "off" ? 2 : 0;
    g.settings.depthTest = enumFrom(s, "depthTest", kDepthTests, DepthTest::LessEqual);
    g.settings.alphaClip = s.value("alphaClip", false);
    g.settings.normalSpace = enumFrom(s, "normalSpace", kNormalSpaces, NormalSpace::Tangent);
    g.settings.queue = s.value("queue", 0);
    g.settings.surface = enumFrom(s, "surface", kSurfaces, SurfaceType::Standard);
    for (const json& pj : j.value("properties", json::array())) {
        Property p;
        p.id = pj.value("id", "");
        p.name = pj.value("name", "");
        p.reference = pj.value("reference", "");
        p.type = enumFrom(pj, "type", kPropertyTypes, ShaderPropertyType::Float);
        p.value = toArray(pj.value("value", json()));
        p.hdr = pj.value("hdr", false);
        p.slider = pj.value("slider", false);
        p.rangeMin = pj.value("min", 0.0f);
        p.rangeMax = pj.value("max", 1.0f);
        p.exposed = pj.value("exposed", true);
        p.texture = hexToId(pj.value("texture", ""));
        p.textureDefault = enumFrom(pj, "default", kTextureDefaults, TextureDefault::White);
        p.filter = enumFrom(pj, "filter", kFilters, SamplerFilter::Trilinear);
        p.wrap = enumFrom(pj, "wrap", kWraps, SamplerWrap::Repeat);
        if (p.id.empty()) p.id = g.newPropertyId();
        if (p.reference.empty()) p.reference = g.uniqueReference(referenceFromName(p.name));
        g.properties.push_back(std::move(p));
    }
    if (const auto sub = j.find("subgraph"); sub != j.end() && sub->is_object()) {
        g.subgraph = true;
        for (const json& oj : sub->value("outputs", json::array())) {
            if (!oj.is_object()) continue;
            SubgraphOutput o;
            o.name = oj.value("name", "Out");
            o.type = portTypeFromId(oj.value("type", ""), PortType::Vec3);
            g.outputs.push_back(std::move(o));
        }
    }
    for (const json& nj : j.value("nodes", json::array())) {
        Node n;
        n.id = nj.value("id", 0u);
        n.type = nj.value("type", "");
        const json pos = nj.value("pos", json::array());
        if (pos.is_array() && pos.size() >= 2) {
            n.x = pos[0].get<float>();
            n.y = pos[1].get<float>();
        }
        const json valuesJson = nj.value("values", json::object());
        for (const auto& [k, v] : valuesJson.items()) n.values[std::atoi(k.c_str())] = toArray(v);
        const json texturesJson = nj.value("textures", json::object());
        for (const auto& [k, v] : texturesJson.items())
            if (v.is_string()) n.textures[std::atoi(k.c_str())] = hexToId(v.get<std::string>());
        const json optionsJson = nj.value("options", json::object());
        for (const auto& [k, v] : optionsJson.items()) {
            if (v.is_number_integer()) n.choices[k] = v.get<int>();
            else if (v.is_string()) n.texts[k] = v.get<std::string>();
        }
        n.collapsed = nj.value("collapsed", false);
        n.preview = nj.value("preview", false);
        if (n.id == kNoNode || n.type.empty()) continue;
        g.nextId = std::max(g.nextId, n.id + 1);
        g.nodes.push_back(std::move(n));
    }
    for (const json& lj : j.value("links", json::array())) {
        if (!lj.is_array() || lj.size() != 4) continue;
        Link l{lj[0].get<NodeId>(), lj[1].get<int>(), lj[2].get<NodeId>(), lj[3].get<int>()};
        if (!g.find(l.fromNode) || !g.find(l.toNode)) continue;
        if (g.linkTo(l.toNode, l.toPort)) {
            // only Flow inputs (VFX Graph contexts) take several links
            std::vector<PortDef> ins, outs;
            NodeLibrary::instance().portsOf(*g.find(l.toNode), ins, outs, &g);
            if (l.toPort >= static_cast<int>(ins.size()) || ins[static_cast<size_t>(l.toPort)].type != PortType::Flow) continue;
            bool same = false;
            for (const Link& o : g.links) same |= o.fromNode == l.fromNode && o.fromPort == l.fromPort && o.toNode == l.toNode && o.toPort == l.toPort;
            if (same) continue;
        }
        g.links.push_back(l);
    }
    for (const json& nj : j.value("notes", json::array())) {
        Note n;
        n.id = nj.value("id", 0u);
        const json r = nj.value("rect", json::array());
        if (r.is_array() && r.size() == 4) {
            n.x = r[0].get<float>();
            n.y = r[1].get<float>();
            n.w = r[2].get<float>();
            n.h = r[3].get<float>();
        }
        n.text = nj.value("text", "");
        g.notes.push_back(std::move(n));
    }
    const json view = j.value("view", json::array());
    if (view.is_array() && view.size() == 3) {
        g.viewX = view[0].get<float>();
        g.viewY = view[1].get<float>();
        g.zoom = std::clamp(view[2].get<float>(), 0.2f, 2.5f);
    }
    if (g.subgraph) {
        if (!g.subgraphOutput()) g.add("master.subgraph", 300, 0);
        return true;
    }
    // a graph always has both master nodes
    if (!g.master(true)) g.add("master.vertex", 300, -40);
    if (!g.master(false)) g.add("master.fragment", 300, 160);
    return true;
}

bool loadGraph(const fs::path& path, Graph& out, std::string* error) {
    std::ifstream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    json j = json::parse(in, nullptr, false);
    if (j.is_discarded()) {
        if (error) *error = "not valid JSON: " + path.string();
        return false;
    }
    return fromJson(j, out, error);
}

bool saveGraph(const fs::path& path, const Graph& graph, std::string* error) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    out << toJson(graph).dump(1) << '\n';
    return static_cast<bool>(out);
}

}  // namespace me::shadergraph

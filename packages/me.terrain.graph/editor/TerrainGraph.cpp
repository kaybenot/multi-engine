#include "TerrainGraph.h"

#include <algorithm>
#include <fstream>

#include "GraphNodes.h"

namespace me::terraingraph {
using json = nlohmann::json;

bool canConnect(PortType from, PortType to) {
    if (from == PortType::Curve || to == PortType::Curve) return from == to;
    return true;  // fields and masks connect freely
}

const char* portTypeName(PortType type) {
    switch (type) {
        case PortType::Mask: return "Mask";
        case PortType::Curve: return "Curve";
        default: return "Field";
    }
}

// ================================================================================ curve

float Curve::evaluate(float x) const {
    if (points.empty()) return x;
    if (x <= points.front().first) return points.front().second;
    if (x >= points.back().first) return points.back().second;
    for (size_t i = 1; i < points.size(); ++i)
        if (x <= points[i].first) {
            const auto& [x0, y0] = points[i - 1];
            const auto& [x1, y1] = points[i];
            const float t = x1 > x0 ? (x - x0) / (x1 - x0) : 0.0f;
            return y0 + (y1 - y0) * t;
        }
    return points.back().second;
}

void Curve::sort() { std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.first < b.first; }); }

// ================================================================================ graph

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
    if (const NodeDef* def = NodeLibrary::instance().find(type))
        for (const ParamDef& p : def->params)
            if (p.kind == ParamKind::Text || p.kind == ParamKind::File) n.texts[p.name] = p.text;
    nodes.push_back(std::move(n));
    return nodes.back().id;
}

void Graph::remove(NodeId id) {
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.id == id; }), nodes.end());
    links.erase(std::remove_if(links.begin(), links.end(), [&](const Link& l) { return l.fromNode == id || l.toNode == id; }), links.end());
}

void Graph::disconnectInput(NodeId node, int input) {
    links.erase(std::remove_if(links.begin(), links.end(), [&](const Link& l) { return l.toNode == node && l.toPort == input; }), links.end());
}

bool Graph::reaches(NodeId from, NodeId to) const {
    if (from == to) return true;
    std::vector<NodeId> stack{from}, seen;
    while (!stack.empty()) {
        const NodeId n = stack.back();
        stack.pop_back();
        if (n == to) return true;
        if (std::find(seen.begin(), seen.end(), n) != seen.end()) continue;
        seen.push_back(n);
        for (const Link& l : links)
            if (l.fromNode == n) stack.push_back(l.toNode);
    }
    return false;
}

bool Graph::connect(NodeId from, int output, NodeId to, int input, std::string* why) {
    const Node* a = find(from);
    const Node* b = find(to);
    const NodeDef* da = a ? NodeLibrary::instance().find(a->type) : nullptr;
    const NodeDef* db = b ? NodeLibrary::instance().find(b->type) : nullptr;
    if (!da || !db || output < 0 || input < 0 || output >= static_cast<int>(da->outputs.size()) || input >= static_cast<int>(db->inputs.size())) return false;
    if (!canConnect(da->outputs[static_cast<size_t>(output)].type, db->inputs[static_cast<size_t>(input)].type)) {
        if (why) *why = std::string(portTypeName(da->outputs[static_cast<size_t>(output)].type)) + " -> " + portTypeName(db->inputs[static_cast<size_t>(input)].type);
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

float Graph::value(const Node& node, const std::string& name) const {
    if (auto it = node.values.find(name); it != node.values.end()) return it->second;
    if (const NodeDef* def = NodeLibrary::instance().find(node.type)) {
        for (const ParamDef& p : def->params)
            if (p.name == name) return p.value;
        for (const PortDef& p : def->inputs)
            if (p.name == name) return p.value;
    }
    return 0.0f;
}

Graph makeDefaultGraph() {
    Graph g;
    const NodeId noise = g.add("noise.fbm", 0.0f, 0.0f);
    const NodeId out = g.add("output.height", 320.0f, 0.0f);
    g.connect(noise, 0, out, 0);
    g.viewX = -60.0f;
    g.viewY = -120.0f;
    return g;
}

// ================================================================================ files

json toJson(const Graph& g) {
    json nodes = json::array(), links = json::array();
    for (const Node& n : g.nodes) {
        json values = json::object(), texts = json::object();
        for (const auto& [k, v] : n.values) values[k] = v;
        for (const auto& [k, v] : n.texts) texts[k] = v;
        json node = {{"id", n.id}, {"type", n.type}, {"x", n.x}, {"y", n.y}, {"values", values}, {"texts", texts}, {"thumbnail", n.thumbnail}};
        if (const NodeDef* def = NodeLibrary::instance().find(n.type); def && std::any_of(def->outputs.begin(), def->outputs.end(), [](const PortDef& p) {
                return p.type == PortType::Curve;
            })) {
            json points = json::array();
            for (const auto& [x, y] : n.curve.points) points.push_back({x, y});
            node["curve"] = points;
        }
        nodes.push_back(std::move(node));
    }
    for (const Link& l : g.links) links.push_back({l.fromNode, l.fromPort, l.toNode, l.toPort});
    return {{"version", kGraphVersion}, {"nextId", g.nextId}, {"view", {g.viewX, g.viewY, g.zoom}}, {"nodes", nodes}, {"links", links}};
}

bool fromJson(const json& j, Graph& out, std::string* error) {
    auto fail = [&](const char* what) {
        if (error) *error = what;
        return false;
    };
    if (!j.is_object()) return fail("not a terrain graph");
    if (j.value("version", 0) > kGraphVersion) return fail("made by a newer version of the engine");
    Graph g;
    g.nextId = j.value("nextId", 1u);
    if (auto v = j.find("view"); v != j.end() && v->is_array() && v->size() == 3) {
        g.viewX = (*v)[0].get<float>();
        g.viewY = (*v)[1].get<float>();
        g.zoom = std::clamp((*v)[2].get<float>(), 0.2f, 2.5f);
    }
    if (auto ns = j.find("nodes"); ns != j.end() && ns->is_array())
        for (const json& nj : *ns) {
            Node n;
            n.id = nj.value("id", 0u);
            n.type = nj.value("type", std::string());
            n.x = nj.value("x", 0.0f);
            n.y = nj.value("y", 0.0f);
            n.thumbnail = nj.value("thumbnail", true);
            if (auto vs = nj.find("values"); vs != nj.end() && vs->is_object())
                for (auto it = vs->begin(); it != vs->end(); ++it)
                    if (it->is_number()) n.values[it.key()] = it->get<float>();
            if (auto ts = nj.find("texts"); ts != nj.end() && ts->is_object())
                for (auto it = ts->begin(); it != ts->end(); ++it)
                    if (it->is_string()) n.texts[it.key()] = it->get<std::string>();
            if (auto cs = nj.find("curve"); cs != nj.end() && cs->is_array()) {
                n.curve.points.clear();
                for (const json& p : *cs)
                    if (p.is_array() && p.size() == 2) n.curve.points.emplace_back(p[0].get<float>(), p[1].get<float>());
                n.curve.sort();
            }
            if (n.id == kNoNode || n.type.empty() || g.find(n.id)) continue;
            g.nextId = std::max(g.nextId, n.id + 1);
            g.nodes.push_back(std::move(n));
        }
    if (auto ls = j.find("links"); ls != j.end() && ls->is_array())
        for (const json& lj : *ls) {
            if (!lj.is_array() || lj.size() != 4) continue;
            const Link l{lj[0].get<NodeId>(), lj[1].get<int>(), lj[2].get<NodeId>(), lj[3].get<int>()};
            if (g.find(l.fromNode) && g.find(l.toNode) && !g.linkTo(l.toNode, l.toPort)) g.links.push_back(l);
        }
    out = std::move(g);
    return true;
}

bool loadGraph(const std::filesystem::path& path, Graph& out, std::string* error) {
    std::ifstream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded()) {
        if (error) *error = path.string() + ": invalid JSON";
        return false;
    }
    return fromJson(j, out, error);
}

bool saveGraph(const std::filesystem::path& path, const Graph& graph, std::string* error) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    out << toJson(graph).dump(2) << '\n';
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    return true;
}

}  // namespace me::terraingraph

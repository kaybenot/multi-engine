#include "Subgraph.h"

#include <algorithm>
#include <set>

namespace me::shadergraph {

namespace {

PortDef propertyPort(const Property& p) {
    PortDef d;
    d.name = p.name;
    d.value = p.value;
    switch (p.type) {
        case ShaderPropertyType::Vector2: d.type = PortType::Vec2; break;
        case ShaderPropertyType::Vector3: d.type = PortType::Vec3; break;
        case ShaderPropertyType::Vector4: d.type = PortType::Vec4; break;
        case ShaderPropertyType::Color:
            d.type = PortType::Vec4;
            d.color = true;
            break;
        case ShaderPropertyType::Bool: d.type = PortType::Bool; break;
        case ShaderPropertyType::Texture2D: d.type = PortType::Texture2D; break;
        default: d.type = PortType::Float; break;
    }
    return d;
}

void subgraphPorts(const Node& node, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
    ins.clear();
    outs.clear();
    const auto info = SubgraphLibrary::instance().find(subgraphAsset(node.type));
    if (!info) return;
    for (const Property& p : info->graph.properties) ins.push_back(propertyPort(p));
    for (const SubgraphOutput& o : info->graph.outputs) outs.push_back(out(o.name, o.type));
}

void collectUsed(const Graph& graph, std::vector<uint64_t>& used, int depth) {
    if (depth > 16) return;
    for (const Node& n : graph.nodes) {
        const uint64_t asset = subgraphAsset(n.type);
        if (!asset || std::find(used.begin(), used.end(), asset) != used.end()) continue;
        used.push_back(asset);
        if (const auto info = SubgraphLibrary::instance().find(asset)) collectUsed(info->graph, used, depth + 1);
    }
}

}  // namespace

SubgraphLibrary& SubgraphLibrary::instance() {
    static SubgraphLibrary lib;
    return lib;
}

void SubgraphLibrary::set(uint64_t asset, std::string name, Graph graph) {
    auto info = std::make_shared<SubgraphInfo>();
    info->asset = asset;
    info->name = std::move(name);
    info->graph = std::move(graph);
    info->graph.subgraph = true;
    std::lock_guard lock(mutex_);
    subgraphs_[asset] = std::move(info);
}

void SubgraphLibrary::replaceAll(std::vector<SubgraphInfo> subgraphs) {
    std::map<uint64_t, std::shared_ptr<const SubgraphInfo>> next;
    for (SubgraphInfo& s : subgraphs) {
        s.graph.subgraph = true;
        const uint64_t asset = s.asset;
        next[asset] = std::make_shared<SubgraphInfo>(std::move(s));
    }
    std::lock_guard lock(mutex_);
    subgraphs_ = std::move(next);
}

std::shared_ptr<const SubgraphInfo> SubgraphLibrary::find(uint64_t asset) const {
    std::lock_guard lock(mutex_);
    auto it = subgraphs_.find(asset);
    return it != subgraphs_.end() ? it->second : nullptr;
}

std::vector<NodeDef> SubgraphLibrary::nodeDefs() const {
    std::vector<std::shared_ptr<const SubgraphInfo>> all;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [id, info] : subgraphs_) all.push_back(info);
    }
    std::vector<NodeDef> defs;
    for (const auto& info : all) defs.push_back(subgraphNodeDef(*info));
    return defs;
}

std::string subgraphNodeType(uint64_t asset) { return "subgraph." + AssetDatabase::idToString(asset); }

uint64_t subgraphAsset(const std::string& nodeType) {
    if (nodeType.size() != 9 + 16 || nodeType.rfind("subgraph.", 0) != 0) return 0;
    return AssetDatabase::idFromString(std::string_view(nodeType).substr(9));
}

NodeDef subgraphNodeDef(const SubgraphInfo& info) {
    NodeDef d;
    d.id = subgraphNodeType(info.asset);
    d.name = info.name;
    d.category = "Subgraphs";
    d.description = "A subgraph: its properties are the inputs, its Output node the outputs. Double-click the node to open it.";
    d.ports = subgraphPorts;
    d.keywords = {"subgraph"};
    return d;
}

const NodeDef* fallbackSubgraphDef() {
    static const NodeDef def = [] {
        NodeDef d;
        d.id = "subgraph";
        d.name = "Subgraph";
        d.category = "Subgraphs";
        d.ports = subgraphPorts;
        d.hidden = true;
        return d;
    }();
    return &def;
}

void registerSubgraphNodes(NodeLibrary& lib) {
    {
        NodeDef d;
        d.id = "master.subgraph";
        d.name = "Output";
        d.category = "Master";
        d.description = "The outputs of this subgraph: what the node that uses it gives to the nodes after it. Add outputs in the Graph tab.";
        d.hidden = true;
        d.removable = false;
        d.ports = [](const Node&, const Graph* g, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            ins.clear();
            outs.clear();
            if (g)
                for (const SubgraphOutput& o : g->outputs) ins.push_back(in(o.name, o.type));
        };
        lib.add(d);
    }
    {
        // Put where a subgraph node was: its inputs and outputs (see flattenSubgraphs).
        NodeDef d;
        d.id = "subgraph.value";
        d.name = "Subgraph Value";
        d.category = "Subgraphs";
        d.hidden = true;
        d.options = {OptionDef{"Type", {}, 0, "float", false}};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            auto t = n.texts.find("Type");
            const PortType type = portTypeFromId(t != n.texts.end() ? t->second : std::string(), PortType::Float);
            PortDef p = in("In", type);
            p.color = n.texts.count("Color") != 0;
            ins = {p};
            outs = {out("Out", type)};
        };
        d.emit = [](EmitContext& c) {
            if (c.outputType(0) == PortType::Texture2D) c.setTextureOutput(0, c.textureInput(0));
            else c.line(c.output(0) + " = " + c.input(0) + ";");
        };
        lib.add(d);
    }
}

std::vector<NodeDef> scanSubgraphs(const AssetDatabase& assets, std::vector<std::string>* problems) {
    std::vector<SubgraphInfo> found;
    for (const AssetInfo* info : assets.all()) {
        if (info->path.extension() != ".shadersubgraph") continue;
        SubgraphInfo s;
        s.asset = info->id;
        const std::u8string stem = info->path.stem().u8string();
        s.name.assign(stem.begin(), stem.end());
        std::string error;
        if (!loadGraph(info->path, s.graph, &error)) {
            if (problems) problems->push_back(info->relative + ": " + error);
            continue;
        }
        found.push_back(std::move(s));
    }
    SubgraphLibrary::instance().replaceAll(std::move(found));
    return SubgraphLibrary::instance().nodeDefs();
}

bool hasSubgraphs(const Graph& graph) {
    return std::any_of(graph.nodes.begin(), graph.nodes.end(), [](const Node& n) { return subgraphAsset(n.type) != 0; });
}

std::vector<uint64_t> subgraphsUsed(const Graph& graph) {
    std::vector<uint64_t> used;
    collectUsed(graph, used, 0);
    return used;
}

FlatGraph flattenSubgraphs(const Graph& graph) {
    FlatGraph f;
    f.graph = graph;
    Graph& g = f.graph;
    NodeId next = g.nextId;
    for (const Node& n : g.nodes) next = std::max(next, n.id + 1);
    std::map<NodeId, std::vector<uint64_t>> chain;  // subgraphs a copied node sits in (outermost first)
    for (int pass = 0; pass < 32; ++pass) {
        std::vector<NodeId> todo;
        for (const Node& n : g.nodes)
            if (subgraphAsset(n.type)) todo.push_back(n.id);
        if (todo.empty()) break;
        for (const NodeId sid : todo) {
            const Node* found = g.find(sid);
            if (!found) continue;
            const Node s = *found;
            const uint64_t asset = subgraphAsset(s.type);
            const bool top = f.origin.count(sid) == 0;
            const NodeId originId = top ? sid : f.origin[sid];
            std::vector<uint64_t> inside = chain[sid];
            // take the subgraph node out with its links
            std::vector<Link> into, from;
            for (const Link& l : g.links) {
                if (l.toNode == sid) into.push_back(l);
                if (l.fromNode == sid) from.push_back(l);
            }
            g.links.erase(std::remove_if(g.links.begin(), g.links.end(), [&](const Link& l) { return l.toNode == sid || l.fromNode == sid; }),
                          g.links.end());
            g.nodes.erase(std::remove_if(g.nodes.begin(), g.nodes.end(), [&](const Node& n) { return n.id == sid; }), g.nodes.end());

            const auto info = SubgraphLibrary::instance().find(asset);
            if (!info) {
                f.errors.push_back({originId, "the subgraph of this node is missing (was its .shadersubgraph file deleted?)"});
                continue;
            }
            if (std::find(inside.begin(), inside.end(), asset) != inside.end()) {
                f.errors.push_back({originId, "the subgraph '" + info->name + "' uses itself"});
                continue;
            }
            if (inside.size() >= 16) {
                f.errors.push_back({originId, "subgraphs are nested too deep"});
                continue;
            }
            inside.push_back(asset);
            const Graph& sub = info->graph;
            auto place = [&](Node n) {
                n.id = next++;
                f.origin[n.id] = originId;
                chain[n.id] = inside;
                g.nodes.push_back(std::move(n));
                return g.nodes.back().id;
            };
            // inputs: a value node per property, fed by what fed the subgraph node
            std::map<std::string, NodeId> inputNodes;
            for (size_t i = 0; i < sub.properties.size(); ++i) {
                const Property& p = sub.properties[i];
                const PortDef port = propertyPort(p);
                Node v;
                v.type = "subgraph.value";
                v.x = s.x;
                v.y = s.y;
                v.texts["Type"] = portTypeId(port.type);
                if (port.color) v.texts["Color"] = "1";
                const int input = static_cast<int>(i);
                auto value = s.values.find(input);
                v.values[0] = value != s.values.end() ? value->second : p.value;
                auto texture = s.textures.find(input);
                v.textures[0] = texture != s.textures.end() && texture->second ? texture->second : p.texture;
                v.choices["Default"] = static_cast<int>(p.textureDefault);
                v.choices["Filter"] = static_cast<int>(p.filter);
                v.choices["Wrap"] = static_cast<int>(p.wrap);
                const NodeId id = place(std::move(v));
                inputNodes[p.id] = id;
                if (top) f.inputs[{id, 0}] = {sid, input};
            }
            // outputs: a value node per output, read by what read the subgraph node
            std::vector<NodeId> outputNodes;
            for (size_t k = 0; k < sub.outputs.size(); ++k) {
                Node v;
                v.type = "subgraph.value";
                v.x = s.x;
                v.y = s.y;
                v.texts["Type"] = portTypeId(sub.outputs[k].type);
                const NodeId id = place(std::move(v));
                outputNodes.push_back(id);
                if (top) f.outputs[{sid, static_cast<int>(k)}] = id;
            }
            // the subgraph's own nodes
            const NodeId outputNode = sub.subgraphOutput();
            std::map<NodeId, NodeId> ids;
            for (const Node& n : sub.nodes) {
                if (n.type == "property" || n.id == outputNode || n.type == "master.vertex" || n.type == "master.fragment") continue;
                Node c = n;
                c.x += s.x;
                c.y += s.y;
                c.preview = false;
                ids[n.id] = place(std::move(c));
            }
            for (const Link& l : sub.links) {
                Link copy{};
                const Node* src = sub.find(l.fromNode);
                if (!src) continue;
                if (src->type == "property") {
                    auto p = src->texts.find("Property");
                    auto it = p != src->texts.end() ? inputNodes.find(p->second) : inputNodes.end();
                    if (it == inputNodes.end()) continue;
                    copy.fromNode = it->second;
                    copy.fromPort = 0;
                } else {
                    auto it = ids.find(l.fromNode);
                    if (it == ids.end()) continue;
                    copy.fromNode = it->second;
                    copy.fromPort = l.fromPort;
                }
                if (l.toNode == outputNode) {
                    if (l.toPort < 0 || l.toPort >= static_cast<int>(outputNodes.size())) continue;
                    copy.toNode = outputNodes[static_cast<size_t>(l.toPort)];
                    copy.toPort = 0;
                } else {
                    auto it = ids.find(l.toNode);
                    if (it == ids.end()) continue;
                    copy.toNode = it->second;
                    copy.toPort = l.toPort;
                }
                g.links.push_back(copy);
            }
            for (const Link& l : into)
                if (l.toPort >= 0 && l.toPort < static_cast<int>(sub.properties.size()))
                    g.links.push_back({l.fromNode, l.fromPort, inputNodes[sub.properties[static_cast<size_t>(l.toPort)].id], 0});
            for (const Link& l : from)
                if (l.fromPort >= 0 && l.fromPort < static_cast<int>(outputNodes.size()))
                    g.links.push_back({outputNodes[static_cast<size_t>(l.fromPort)], 0, l.toNode, l.toPort});
        }
    }
    g.nextId = next;
    return f;
}

}  // namespace me::shadergraph

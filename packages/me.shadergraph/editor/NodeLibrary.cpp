#include "NodeLibrary.h"

#include <algorithm>

#include "Subgraph.h"

namespace me::shadergraph {

NodeLibrary& NodeLibrary::instance() {
    static NodeLibrary lib = [] {
        NodeLibrary l;
        registerMasterNodes(l);
        registerInputNodes(l);
        registerMathNodes(l);
        registerArtisticNodes(l);
        registerProceduralNodes(l);
        registerLayerNodes(l);
        registerUvNodes(l);
        registerUtilityNodes(l);
        registerSubgraphNodes(l);
        l.builtinCount_ = l.defs_.size();
        return l;
    }();
    return lib;
}

void NodeLibrary::add(NodeDef def) {
    for (NodeDef& d : defs_)
        if (d.id == def.id) {
            d = std::move(def);
            return;
        }
    defs_.push_back(std::move(def));
}

const NodeDef* NodeLibrary::find(const std::string& id) const {
    for (const NodeDef& d : defs_)
        if (d.id == id) return &d;
    if (subgraphAsset(id)) return fallbackSubgraphDef();  // a subgraph not scanned yet (or deleted: no ports)
    return nullptr;
}

void NodeLibrary::portsOf(const Node& node, std::vector<PortDef>& inputs, std::vector<PortDef>& outputs, const Graph* graph) const {
    inputs.clear();
    outputs.clear();
    const NodeDef* def = find(node.type);
    if (!def) return;
    if (def->ports) {
        def->ports(node, graph, inputs, outputs);
        return;
    }
    inputs = def->inputs;
    outputs = def->outputs;
}

void NodeLibrary::addBuiltin(NodeDef def) {
    for (NodeDef& d : defs_)
        if (d.id == def.id) {
            d = std::move(def);
            return;
        }
    defs_.insert(defs_.begin() + static_cast<std::ptrdiff_t>(builtinCount_), std::move(def));
    ++builtinCount_;
}

void NodeLibrary::setProjectNodes(std::vector<NodeDef> defs) {
    defs_.resize(builtinCount_);
    for (NodeDef& d : defs) defs_.push_back(std::move(d));
}

PortDef in(const std::string& name, PortType type, std::array<float, 4> value) {
    PortDef p;
    p.name = name;
    p.type = type;
    p.value = value;
    return p;
}

PortDef inBound(const std::string& name, PortType type, Binding binding) {
    PortDef p;
    p.name = name;
    p.type = type;
    p.binding = binding;
    return p;
}

PortDef inColor(const std::string& name, std::array<float, 4> value) {
    PortDef p;
    p.name = name;
    p.type = PortType::Vec4;
    p.value = value;
    p.color = true;
    return p;
}

PortDef out(const std::string& name, PortType type) {
    PortDef p;
    p.name = name;
    p.type = type;
    return p;
}

OptionDef choice(const std::string& name, std::vector<std::string> choices, int defaultChoice) {
    OptionDef o;
    o.name = name;
    o.choices = std::move(choices);
    o.defaultChoice = defaultChoice;
    return o;
}

}  // namespace me::shadergraph

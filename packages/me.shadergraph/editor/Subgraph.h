#pragma once
// Subgraphs: nodes of one graph reused in others as a single node.
//
// A subgraph is a .shadersubgraph file: a Graph with `subgraph` set. Its blackboard properties
// are the inputs of the node that uses it (values typed on that node, or what is connected), and
// its Output node collects the outputs (Graph::outputs: name and type of each).
//
// Every subgraph of the project becomes a node type "subgraph.<asset id>" (category Subgraphs).
// Code generation does not know about subgraphs: before it runs, flattenSubgraphs() copies the
// nodes of every subgraph into the graph that uses it (nested subgraphs too), so a subgraph
// costs nothing at run time and every node works inside one. Errors in the copied nodes point to
// the subgraph node.
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Graph.h"
#include "NodeLibrary.h"
#include "me/assets/AssetDatabase.h"

namespace me::shadergraph {

struct SubgraphInfo {
    uint64_t asset = 0;
    std::string name;  // shown on the node (the file name)
    Graph graph;
};

// The project's subgraphs (thread-safe: graphs compile on worker threads).
class SubgraphLibrary {
public:
    static SubgraphLibrary& instance();
    void set(uint64_t asset, std::string name, Graph graph);  // adds or replaces one
    void replaceAll(std::vector<SubgraphInfo> subgraphs);
    std::shared_ptr<const SubgraphInfo> find(uint64_t asset) const;
    std::vector<NodeDef> nodeDefs() const;  // one node type per subgraph

private:
    mutable std::mutex mutex_;
    std::map<uint64_t, std::shared_ptr<const SubgraphInfo>> subgraphs_;
};

std::string subgraphNodeType(uint64_t asset);  // "subgraph.<16 hex digits>"
uint64_t subgraphAsset(const std::string& nodeType);  // 0 when not a subgraph node
NodeDef subgraphNodeDef(const SubgraphInfo& info);
// The definition of a "subgraph.<id>" node whose subgraph is not (or not yet) in the node menu.
const NodeDef* fallbackSubgraphDef();
// Output node of subgraphs and the value node flattening puts at their inputs and outputs.
void registerSubgraphNodes(NodeLibrary& lib);

// Loads every .shadersubgraph of the project into the library; returns their node types.
std::vector<NodeDef> scanSubgraphs(const AssetDatabase& assets, std::vector<std::string>* problems = nullptr);

bool hasSubgraphs(const Graph& graph);
// Subgraphs a graph uses, nested ones included (each once).
std::vector<uint64_t> subgraphsUsed(const Graph& graph);

struct FlatGraph {
    Graph graph;                      // with the nodes of every subgraph in place of the subgraph nodes
    std::map<NodeId, NodeId> origin;  // a node copied from a subgraph -> the subgraph node of the original graph
    // Value nodes at the inputs of a subgraph node of the original graph: (value node, 0) -> (subgraph node, input)
    std::map<std::pair<NodeId, int>, std::pair<NodeId, int>> inputs;
    // (subgraph node of the original graph, output) -> the value node carrying that output
    std::map<std::pair<NodeId, int>, NodeId> outputs;
    std::vector<std::pair<NodeId, std::string>> errors;  // missing subgraphs, a subgraph inside itself
};
FlatGraph flattenSubgraphs(const Graph& graph);

}  // namespace me::shadergraph

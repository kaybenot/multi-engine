#pragma once
// Terrain graph: the document of the Terrain Graph window, saved as a .terraingraph file (JSON
// with a version). Nodes come from the node library (GraphNodes.h); links connect an output of
// one node to an input of another. A graph has exactly one Height Output (the generated heights)
// and any number of Mask Outputs (named masks the terrain material's rules can read).
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Curve.h"

namespace me::terraingraph {

using NodeId = uint32_t;
inline constexpr NodeId kNoNode = 0;
inline constexpr int kGraphVersion = 1;

// What flows through a port. Field: a value per sample (heights in meters, or any number). Mask: a
// field meant to be 0..1 (the two connect freely; the type only says what to expect). Curve: a
// curve (Curve node -> Curve Remap).
enum class PortType : uint8_t { Field, Mask, Curve };
bool canConnect(PortType from, PortType to);
const char* portTypeName(PortType type);

// The engine's curve; one without keys leaves values as they are.
using me::Curve;
inline float evaluateCurve(const Curve& curve, float x) { return curve.empty() ? x : curve.evaluate(x); }

struct Link {
    NodeId fromNode = kNoNode;
    int fromPort = 0;  // output index
    NodeId toNode = kNoNode;
    int toPort = 0;    // input index
};

struct Node {
    NodeId id = kNoNode;
    std::string type;    // node definition id, e.g. "noise.fbm"
    float x = 0, y = 0;  // canvas position (top-left)
    // Parameters and the values of unconnected inputs, by name (choices: their index).
    std::map<std::string, float> values;
    std::map<std::string, std::string> texts;  // text parameters (mask names, files)
    Curve curve = Curve::lines({{0.0f, 0.0f}, {1.0f, 1.0f}});  // curve nodes
    bool thumbnail = true;                     // the preview image on the node
};

struct Graph {
    std::vector<Node> nodes;
    std::vector<Link> links;
    NodeId nextId = 1;
    float viewX = 0, viewY = 0, zoom = 1.0f;  // canvas view (saved so the graph opens where it was left)

    Node* find(NodeId id);
    const Node* find(NodeId id) const;
    const Link* linkTo(NodeId node, int input) const;
    NodeId add(const std::string& type, float x, float y);  // with the definition's defaults
    void remove(NodeId id);                                 // with its links
    void disconnectInput(NodeId node, int input);
    // Replaces an existing link into the input. False if the types do not fit or it makes a loop.
    bool connect(NodeId from, int output, NodeId to, int input, std::string* why = nullptr);
    bool reaches(NodeId from, NodeId to) const;  // is `to` downstream of `from`?
    float value(const Node& node, const std::string& name) const;  // the node's value or its definition's default
};

// A new graph: fBm noise into the Height Output.
Graph makeDefaultGraph();

nlohmann::json toJson(const Graph& graph);
bool fromJson(const nlohmann::json& j, Graph& out, std::string* error = nullptr);
bool loadGraph(const std::filesystem::path& path, Graph& out, std::string* error = nullptr);
bool saveGraph(const std::filesystem::path& path, const Graph& graph, std::string* error = nullptr);

}  // namespace me::terraingraph

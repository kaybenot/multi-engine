#pragma once
// The document of the VFX Graph window, saved as a .vfx file (JSON): a node graph (contexts,
// blocks and operators, links, blackboard properties, sticky notes) plus which blocks are
// stacked in which context, in order.
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "VfxNodes.h"

namespace me::vfxgraph {

struct VfxDocument {
    Graph graph;
    std::map<NodeId, std::vector<NodeId>> blocks;  // context -> its blocks, top to bottom

    NodeId contextOf(NodeId block) const;          // kNoNode when not a block
    bool disabled(NodeId block) const;             // switched off in the editor (not compiled)
    // A new context / operator at a canvas position, a block appended to (or inserted into) a context.
    NodeId addNode(const std::string& type, float x, float y);
    NodeId addBlock(NodeId context, const std::string& type, int at = -1);
    void remove(NodeId node);                      // a context takes its blocks with it
    void moveBlock(NodeId block, NodeId context, int at);
    // Like Graph::connect, but a Flow input keeps its other links (several Spawns into one
    // Initialize, several events into Start). False if the types do not fit or it makes a loop.
    bool connect(NodeId from, int output, NodeId to, int input, std::string* why = nullptr);
};

// ---- canvas layout (graph units; the window multiplies them by its zoom). Shared by the window
// and arrange(), so arranged contexts never overlap. The editor's NodeCanvas lays container nodes
// out with the same inset, gap and add-row numbers (editor/src/NodeCanvas.cpp): keep them equal.
namespace layout {
constexpr float kHeader = 24.0f;        // operator title
constexpr float kContextHeader = 36.0f;
constexpr float kBlockHeader = 24.0f;
constexpr float kRow = 22.0f;
constexpr float kContextWidth = 350.0f;
constexpr float kBlockInset = 6.0f;
constexpr float kBlockGap = 4.0f;
constexpr float kAddRow = 26.0f;
constexpr float kOperatorWidth = 230.0f;  // what arrange() assumes (the window measures text)
}  // namespace layout

// Inputs a context / block shows (Output: Normal / Metallic / Smoothness only when lit, Alpha
// Clip only for the Alpha Clip blend).
std::vector<bool> visibleInputs(const Node& node, const std::vector<shadergraph::PortDef>& ins);
// Options drawn as rows (not internal ones, not multi-line code).
bool optionRow(const shadergraph::OptionDef& o, bool operatorNode);
// Height of a context with its blocks / of an operator, in graph units.
float contextHeight(const VfxDocument& doc, NodeId context);
float operatorHeight(const Graph& g, const Node& node);
// Lays the graph out: one column per particle system (events and spawns, Initialize, Update,
// outputs, top to bottom), the operators feeding a column on its left, notes above. Contexts of
// no system keep their place below.
void arrange(VfxDocument& doc);

// Templates of new effects (Create > Visual Effect > ...): ready to play, easy to change.
enum class Template { Simple, Fire, Smoke, Sparks, Explosion, MagicOrb, Rain, Snow, Fireflies, Fountain, Portal, Trails, Aura, Empty };
struct TemplateInfo {
    Template id;
    const char* name;         // menu / file name
    const char* description;
};
const std::vector<TemplateInfo>& templates();
VfxDocument makeTemplate(Template which);

nlohmann::json toJson(const VfxDocument& doc);
bool fromJson(const nlohmann::json& j, VfxDocument& out, std::string* error = nullptr);
bool loadDocument(const std::filesystem::path& path, VfxDocument& out, std::string* error = nullptr);
bool saveDocument(const std::filesystem::path& path, const VfxDocument& doc, std::string* error = nullptr);

}  // namespace me::vfxgraph

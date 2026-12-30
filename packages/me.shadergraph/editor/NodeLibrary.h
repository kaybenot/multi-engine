#pragma once
// The node library: every kind of node the graph editor offers, what ports it has and the
// Slang code it turns into.
//
// Most nodes are a line of code with placeholders (see Emit below), e.g. Add:
//   "$o0 = $i0 + $i1;"
// Nodes that need more (options that change the code, textures, custom code) give an emit
// function instead. Helper functions used by node code live in the shader library
// (packages/me.render.universal/shaders/lib/me_nodes.slang).
//
// Custom nodes: the "Custom Function" node (code typed in the graph, or a function from a
// .slang file), and node libraries: any .slang file in the project's Assets with functions
// marked "// @node Category/Name" shows up in the node menu (see CustomNodes.h).
#include <array>
#include <functional>
#include <string>
#include <vector>

#include "Graph.h"

namespace me::shadergraph {

// Default of an unconnected input that is not a constant but something of the pixel/vertex.
enum class Binding : uint8_t {
    None,
    UV0,
    PositionOS,
    PositionWS,
    NormalOS,
    NormalWS,
    TangentOS,
    TangentWS,
    ViewDirWS,
    VertexColor,
    TintedColor,  // vertex color x the entity's tint (rgb)
    TintedAlpha,  // its alpha
    ScreenPos,
};

struct PortDef {
    std::string name;
    PortType type = PortType::Float;
    std::array<float, 4> value{0, 0, 0, 0};  // default for unconnected inputs
    Binding binding = Binding::None;
    bool color = false;  // edit the default with a color picker
    TextureDefault texture = TextureDefault::White;  // Texture2D: what the input reads without one (nodes without an option "Default")
};

struct OptionDef {
    std::string name;
    std::vector<std::string> choices;  // empty = free text
    int defaultChoice = 0;
    std::string defaultText;
    bool multiline = false;  // text: code editor
};

enum class StageRule : uint8_t { Any, FragmentOnly, VertexOnly };

class EmitContext;

struct NodeDef {
    std::string id;        // stable, saved in files ("math.add")
    std::string name;      // shown ("Add")
    std::string category;  // menu path ("Math/Basic")
    std::string description;
    std::vector<PortDef> inputs;
    std::vector<PortDef> outputs;
    std::vector<OptionDef> options;
    StageRule stage = StageRule::Any;
    std::string code;                            // template (when emit is empty)
    std::function<void(EmitContext&)> emit;      // custom code generation
    // Ports that depend on the node's settings or on the graph (Custom Function, Property, ...).
    std::function<void(const Node&, const Graph*, std::vector<PortDef>& inputs, std::vector<PortDef>& outputs)> ports;
    bool hidden = false;    // not in the node menu (master nodes, property nodes)
    bool removable = true;  // master nodes are not
    std::vector<std::string> keywords;  // extra search words
};

// Code generation of one node in one stage function. Placeholders in templates:
//   $i0 $i1 ...      input expressions (converted to the input's resolved type)
//   $o0 $o1 ...      output variables (declared by the generator)
//   $T               the resolved dynamic vector type (float, float2, ...)
//   $tex0 $texel0    for Texture2D inputs: the sampler and its texel size (float4)
//   $N               a name unique to this node (for local helper names)
//   $c<name>         the index of option <name>'s choice, e.g. $cMode
//   $IN              the stage input (MEGraphInput)
//   $VS              "1" in the vertex stage, "0" in the fragment stage
class EmitContext {
public:
    virtual ~EmitContext() = default;
    virtual const Node& node() const = 0;
    virtual bool vertexStage() const = 0;
    virtual std::string input(int index) const = 0;     // expression of input `index`
    virtual bool connected(int index) const = 0;
    virtual PortType inputType(int index) const = 0;    // resolved
    virtual std::string output(int index) const = 0;    // output variable name
    virtual PortType outputType(int index) const = 0;   // resolved
    virtual std::string texture(int inputIndex) const = 0;  // sampler of a Texture2D input
    virtual std::string texel(int inputIndex) const = 0;    // its texel size float4
    virtual std::string unique() const = 0;
    virtual int choice(const std::string& option) const = 0;
    virtual std::string text(const std::string& option) const = 0;
    virtual void line(const std::string& code) = 0;             // a statement in the stage function
    virtual void global(const std::string& key, const std::string& code) = 0;  // once per shader (helpers)
    virtual void error(const std::string& message) = 0;
    // Expands a template with the placeholders above.
    virtual std::string expand(const std::string& code) const = 0;
    // A Texture2D output (property nodes): which material texture it is.
    virtual void setTextureOutput(int outputIndex, int propertyIndex) = 0;
    // The material texture a Texture2D input refers to (connected, or picked on the node).
    virtual int textureInput(int inputIndex) = 0;
    virtual int propertyIndex(const std::string& propertyId) const = 0;  // -1 if missing
    virtual const Graph& graph() const = 0;
    virtual std::string assetPath(uint64_t asset) const = 0;  // custom function files ("" if unknown)
};

class NodeLibrary {
public:
    static NodeLibrary& instance();  // the built-in nodes (registered on first use)

    void add(NodeDef def);
    const NodeDef* find(const std::string& id) const;
    const std::vector<NodeDef>& all() const { return defs_; }

    // Ports of a node instance (definition ports, or what `ports` computes from its settings;
    // property nodes need the graph to know their type).
    void portsOf(const Node& node, std::vector<PortDef>& inputs, std::vector<PortDef>& outputs, const Graph* graph = nullptr) const;
    // Project node libraries (custom .slang nodes): replaces the previous set.
    void setProjectNodes(std::vector<NodeDef> defs);
    // Built-in nodes of another graph kind (the VFX Graph): kept when project nodes change.
    void addBuiltin(NodeDef def);

private:
    std::vector<NodeDef> defs_;
    size_t builtinCount_ = 0;
};

// Values the engine provides to every shader (camera, lights, time, ...): the "Engine Inputs"
// list of the graph editor. Each is an "engine" node with one output (texts["Input"] = id).
struct EngineInput {
    std::string id;           // "camera.position"
    std::string group;        // "Camera"
    std::string name;         // "Position"
    PortType type = PortType::Float;
    std::string expression;   // Slang expression (may use IN)
    std::string description;
};
const std::vector<EngineInput>& engineInputs();
const EngineInput* findEngineInput(const std::string& id);

// Parallax Occlusion Mapping (me_relief.slang, docs/design/parallax-relief.md): the node's type, and the helper code whose presence
// makes the generator compile a graph with ME_RELIEF.
inline constexpr const char* kReliefNode = "uv.relief";
inline constexpr const char* kReliefInclude = "me_relief";

// Registration of the built-in node groups (NodesXxx.cpp).
void registerInputNodes(NodeLibrary& lib);
void registerMathNodes(NodeLibrary& lib);
void registerArtisticNodes(NodeLibrary& lib);
void registerProceduralNodes(NodeLibrary& lib);
void registerLayerNodes(NodeLibrary& lib);
void registerUvNodes(NodeLibrary& lib);
void registerUtilityNodes(NodeLibrary& lib);
void registerMasterNodes(NodeLibrary& lib);

// Shorthands for node definitions.
PortDef in(const std::string& name, PortType type, std::array<float, 4> value = {0, 0, 0, 0});
PortDef inBound(const std::string& name, PortType type, Binding binding);
PortDef inColor(const std::string& name, std::array<float, 4> value);
PortDef out(const std::string& name, PortType type);
OptionDef choice(const std::string& name, std::vector<std::string> choices, int defaultChoice = 0);

}  // namespace me::shadergraph

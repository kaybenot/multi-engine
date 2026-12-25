#pragma once
// Shader graph: the document edited in the Shader Graph window and saved as a .shadergraph file
// (JSON). Nodes come from the node library (NodeLibrary.h); links connect an output port of one
// node to an input port of another. Two master nodes ("Vertex" and "Fragment") collect what the
// graph computes; everything else is optional.
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/Material.h"

namespace me::shadergraph {

using NodeId = uint32_t;
inline constexpr NodeId kNoNode = 0;

// What flows through a port. Dynamic is "any float vector": resolved per node from what is
// connected. Float..Vec4 are 1..4 components. Flow is not a value:
// it links contexts of a VFX Graph (package me.vfx), the order things happen in.
enum class PortType : uint8_t { Float = 1, Vec2 = 2, Vec3 = 3, Vec4 = 4, Bool, Mat2, Mat3, Mat4, Texture2D, Dynamic, DynamicMatrix, Flow };

inline bool isVector(PortType t) { return t >= PortType::Float && t <= PortType::Vec4; }
inline bool isMatrix(PortType t) { return t == PortType::Mat2 || t == PortType::Mat3 || t == PortType::Mat4; }
inline int components(PortType t) { return isVector(t) ? static_cast<int>(t) : t == PortType::Bool ? 1 : 0; }
inline PortType vectorOf(int n) { return static_cast<PortType>(n < 1 ? 1 : n > 4 ? 4 : n); }
const char* typeName(PortType t);       // Slang type: float, float3, bool, float4x4, ...
const char* typeLabel(PortType t);      // shown in the UI: Float, Vector 3, ...
bool canConnect(PortType from, PortType to);
// Saved name of a value type (subgraph outputs): float, vector2, vector3, vector4, bool, texture2d.
const char* portTypeId(PortType t);
PortType portTypeFromId(const std::string& id, PortType fallback);

struct Link {
    NodeId fromNode = kNoNode;
    int fromPort = 0;  // output index
    NodeId toNode = kNoNode;
    int toPort = 0;    // input index
};

struct Node {
    NodeId id = kNoNode;
    std::string type;  // node definition id, e.g. "math.add"
    float x = 0, y = 0;  // canvas position (top-left)
    // Values of unconnected inputs (by input index); textures keep an asset id instead.
    std::map<int, std::array<float, 4>> values;
    std::map<int, uint64_t> textures;
    // Node settings (by option name): choices are stored as their index, text as text.
    std::map<std::string, int> choices;
    std::map<std::string, std::string> texts;
    bool collapsed = false;
    bool preview = false;  // show a preview of this node's first output
};

// A value set on materials (the blackboard of the graph).
struct Property {
    std::string id;         // stable within the graph (property nodes refer to it)
    std::string name;       // display name
    std::string reference;  // shader / .mat key, e.g. "_BaseColor"
    ShaderPropertyType type = ShaderPropertyType::Float;
    std::array<float, 4> value{0, 0, 0, 0};
    bool hdr = false;
    bool slider = false;
    float rangeMin = 0.0f, rangeMax = 1.0f;
    bool exposed = true;
    uint64_t texture = 0;
    TextureDefault textureDefault = TextureDefault::White;
    SamplerFilter filter = SamplerFilter::Trilinear;
    SamplerWrap wrap = SamplerWrap::Repeat;
};

// FullScreen: a full-screen effect for renderer features (Full Screen Pass): no mesh; Base Color
// over the whole image, which it reads with the Blit Source node.
enum class MaterialModel : uint8_t { Lit, Unlit, FullScreen };
enum class NormalSpace : uint8_t { Tangent, Object, World };

struct GraphSettings {
    MaterialModel model = MaterialModel::Lit;
    bool transparent = false;
    BlendMode blend = BlendMode::Alpha;
    CullMode cull = CullMode::Back;
    int depthWrite = 0;  // 0 = auto (on when opaque), 1 = on, 2 = off
    DepthTest depthTest = DepthTest::LessEqual;
    bool alphaClip = false;
    NormalSpace normalSpace = NormalSpace::Tangent;
    int queue = 0;
    SurfaceType surface = SurfaceType::Standard;  // (Lit only)

    SurfaceType surfaceType() const { return model == MaterialModel::Lit ? surface : SurfaceType::Standard; }
    bool glass() const { return surfaceType() == SurfaceType::Glass; }
    bool isTransparent() const { return transparent || glass(); }  // (glass is drawn over what shows through it)
};

// The Fragment node's inputs that belong to one surface type, in the node's order after the first eight, which every lit
// surface has. (Their numbers are in graph files: new ones go to the end.)
struct SurfaceInput {
    SurfaceType type;
    const char* field;  // of SGSurface in the generated shader
};
inline constexpr int kFirstSurfaceInput = 8;
inline constexpr SurfaceInput kSurfaceInputs[] = {
    {SurfaceType::ClearCoat, "coat"},          {SurfaceType::ClearCoat, "coatSmoothness"},     {SurfaceType::Cloth, "sheenColor"},
    {SurfaceType::Cloth, "sheenRoughness"},    {SurfaceType::Skin, "subsurface"},              {SurfaceType::Skin, "subsurfaceColor"},
    {SurfaceType::Skin, "thickness"},          {SurfaceType::Leaves, "translucency"},          {SurfaceType::Leaves, "translucencyColor"},
    {SurfaceType::Glass, "transmission"},      {SurfaceType::Glass, "ior"},                    {SurfaceType::Glass, "depth"},
    {SurfaceType::Glass, "absorptionColor"},   {SurfaceType::Glass, "absorptionDistance"},
};

// An output of a subgraph: an input of its Output node, an output of the nodes that use it.
struct SubgraphOutput {
    std::string name;
    PortType type = PortType::Vec3;
};

// A sticky note on the canvas.
struct Note {
    uint32_t id = 0;
    float x = 0, y = 0, w = 220, h = 120;
    std::string text;
};

struct Graph {
    GraphSettings settings;
    // A subgraph (.shadersubgraph, see Subgraph.h): nodes reused in other graphs as one node. Its
    // properties are the node's inputs; the Output node (instead of Vertex and Fragment) collects
    // the outputs. The material settings above do not apply.
    bool subgraph = false;
    std::vector<SubgraphOutput> outputs;
    std::vector<Property> properties;
    std::vector<Node> nodes;
    std::vector<Link> links;
    std::vector<Note> notes;
    NodeId nextId = 1;
    // canvas view (saved so the graph opens where it was left)
    float viewX = 0, viewY = 0, zoom = 1.0f;

    Node* find(NodeId id);
    const Node* find(NodeId id) const;
    const Property* findProperty(const std::string& id) const;
    Property* findProperty(const std::string& id);
    // The link feeding an input, or nullptr.
    const Link* linkTo(NodeId node, int input) const;
    NodeId add(const std::string& type, float x, float y);  // with the definition's defaults
    void remove(NodeId id);                                 // with its links
    void disconnectInput(NodeId node, int input);
    // Replaces an existing link into the input. False if the types do not fit or it makes a loop.
    bool connect(NodeId from, int output, NodeId to, int input, std::string* why = nullptr);
    bool reaches(NodeId from, NodeId to) const;  // is `to` downstream of `from`?
    NodeId master(bool vertex) const;            // the Vertex / Fragment master node
    NodeId subgraphOutput() const;               // the Output node of a subgraph
    std::string uniqueReference(const std::string& base) const;
    std::string newPropertyId() const;
};

// New graph: master nodes + nothing else (lit or unlit).
Graph makeDefaultGraph(MaterialModel model);
// New subgraph: an input (Float), an output (Vector 3) and the Output node.
Graph makeDefaultSubgraph();

nlohmann::json toJson(const Graph& graph);
bool fromJson(const nlohmann::json& j, Graph& out, std::string* error = nullptr);
bool loadGraph(const std::filesystem::path& path, Graph& out, std::string* error = nullptr);
bool saveGraph(const std::filesystem::path& path, const Graph& graph, std::string* error = nullptr);

// Property reference from a display name: "Base Color" -> "_BaseColor".
std::string referenceFromName(const std::string& name);

}  // namespace me::shadergraph

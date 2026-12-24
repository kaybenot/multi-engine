#pragma once
// The node library of terrain graphs: what each node type has (inputs, outputs, parameters) and
// how it computes its outputs. The library is open: other code may add node types (NodeLibrary::add)
// - custom nodes later, or other packages.
//
// Nodes work in world space on a lattice of samples (Lattice): sample (i, j) is at world
// x = phaseX + i * cell, z = phaseZ + j * cell, so terrains side by side with the same cell size
// share their samples and get the same values where they meet. A node computes its outputs over a
// rectangle of the lattice (Region); a node that looks around (blur, erosion, flow) says how far
// (margin) and gets its inputs over a larger rectangle. Lengths in parameters are meters.
//
// Every node is deterministic: the same inputs, parameters and seed give the same values bit for
// bit, whatever the number of threads (rows are split among threads, but each value is computed
// the same way). Noise uses only arithmetic (no library functions that differ between platforms).
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "TerrainGraph.h"
#include "me/terrain/TerrainHeightmap.h"

namespace me::terraingraph {

class WorkerPool;

struct PortDef {
    std::string name;
    PortType type = PortType::Field;
    float value = 0.0f;  // inputs: the value when not connected (editable on the node)
};

enum class ParamKind : uint8_t { Float, Int, Choice, Bool, Text, File };

struct ParamDef {
    std::string name;
    ParamKind kind = ParamKind::Float;
    float value = 0.0f;  // default (Choice: index, Bool: 0 / 1)
    float min = 0.0f, max = 1.0f;  // the slider's range (typing goes beyond)
    std::vector<std::string> choices;
    std::string text;  // Text / File default
    std::string tooltip;
};

// Lattice rectangle [x0, x1) x [z0, z1) of sample indices.
struct Region {
    int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    int width() const { return x1 - x0; }
    int height() const { return z1 - z0; }
    bool empty() const { return x1 <= x0 || z1 <= z0; }
    Region expanded(int n) const { return {x0 - n, z0 - n, x1 + n, z1 + n}; }
    bool contains(const Region& r) const { return r.x0 >= x0 && r.z0 >= z0 && r.x1 <= x1 && r.z1 <= z1; }
    void merge(const Region& r);
    bool operator==(const Region& o) const { return x0 == o.x0 && z0 == o.z0 && x1 == o.x1 && z1 == o.z1; }
};

struct Lattice {
    double phaseX = 0.0, phaseZ = 0.0;  // world position of index 0
    float cell = 1.0f;                   // meters between samples
    double x(int i) const { return phaseX + static_cast<double>(i) * cell; }
    double z(int j) const { return phaseZ + static_cast<double>(j) * cell; }
    bool operator==(const Lattice& o) const { return phaseX == o.phaseX && phaseZ == o.phaseZ && cell == o.cell; }
};

// Values over a region of the lattice, row major.
struct Field {
    Region region;
    std::vector<float> values;
    void allocate(const Region& r, float fill = 0.0f);
    float& at(int i, int j) { return values[static_cast<size_t>(j - region.z0) * static_cast<size_t>(region.width()) + static_cast<size_t>(i - region.x0)]; }
    float get(int i, int j) const;                // clamped to the region
    float sample(double fi, double fj) const;     // bilinear, lattice indices (fractional)
};

struct Range {
    float min = 0.0f, max = 1.0f;
};

// The terrain being generated (UV, size, the current generated layer).
struct TerrainInfo {
    double originX = 0, originY = 0, originZ = 0;  // world position of the corner
    float size = 1.0f;
    const std::vector<float>* current = nullptr;   // its generated layer (Current Generated), or none
    uint32_t currentResolution = 0;
};

struct NodeDef;

// What a node's evaluate() works with.
class EvalContext {
public:
    const Node& node;
    const NodeDef& def;
    const Graph& graph;
    const Lattice& lattice;
    Region region;  // compute the outputs over this
    uint32_t seed;  // the graph's seed
    const TerrainInfo& terrain;
    WorkerPool& pool;
    std::vector<const Field*> inputs;  // per input: its field (nullptr: not connected)
    std::vector<const Curve*> curves;  // per input: the curve of a Curve input (nullptr: none)
    std::vector<Range> inputRanges;    // per input: the range of its values (graphRanges)
    std::vector<Field> outputs;        // per output (allocated over `region` before evaluate)
    Curve curveOut;                    // Curve outputs
    std::function<const Heightmap*(const std::string& file)> heightmap;  // a heightmap file by asset id
    std::string error;                 // set: the node failed (its outputs are 0)

    EvalContext(const Node& n, const NodeDef& d, const Graph& g, const Lattice& l, const Region& r, uint32_t s, const TerrainInfo& t, WorkerPool& p)
        : node(n), def(d), graph(g), lattice(l), region(r), seed(s), terrain(t), pool(p) {}

    float value(const char* name) const { return graph.value(node, name); }
    int choice(const char* name) const { return static_cast<int>(value(name) + 0.5f); }
    std::string text(const char* name) const;
    // Input i at a sample: its field, or the node's value for it when not connected.
    float in(size_t i, int x, int z) const;
    bool connected(size_t i) const { return i < inputs.size() && inputs[i]; }
    // A seed for this node: the graph's seed, the node and its Seed parameter mixed.
    uint32_t nodeSeed(uint32_t salt = 0) const;
    // fn(z) for every row of `region`, spread over the threads.
    void rows(const std::function<void(int z)>& fn) const;
    void rows(const Region& r, const std::function<void(int z)>& fn) const;
};

struct NodeDef {
    std::string id;           // e.g. "noise.fbm"
    std::string name;         // shown on the node (English; translated in the editor)
    std::string category;     // "Generators", "Math", ... (search, header color)
    std::string description;
    std::vector<std::string> keywords;
    std::vector<PortDef> inputs, outputs;
    std::vector<ParamDef> params;
    bool unique = false;      // at most one per graph (Height Output)
    bool output = false;      // an output of the graph (always evaluated)
    // Samples around the output region its inputs must cover (nullptr: none).
    std::function<int(const EvalContext& at)> margin;
    // The outputs' value ranges from the inputs' (nullptr: the first input's, or 0..1). Normalize and
    // the thumbnails use them; they never depend on where the terrain is (seamless).
    std::function<void(const Graph& graph, const Node& node, const std::vector<Range>& in, std::vector<Range>& out)> range;
    std::function<void(EvalContext& context)> evaluate;
};

class NodeLibrary {
public:
    static NodeLibrary& instance();  // with the built-in nodes
    void add(NodeDef def);           // replaces a node type of the same id
    void remove(std::string_view id);
    const NodeDef* find(std::string_view id) const;
    const std::vector<NodeDef>& all() const { return defs_; }

private:
    std::vector<NodeDef> defs_;
};

void registerBuiltinNodes(NodeLibrary& library);

// Noise of the generators, 2D, in -1..1 (voronoi: distances in cells), deterministic.
float perlinNoise(double x, double z, uint32_t seed);
float simplexNoise(double x, double z, uint32_t seed);
void voronoiNoise(double x, double z, uint32_t seed, float jitter, float& f1, float& f2);
uint32_t hashSeed(uint32_t a, uint32_t b);

}  // namespace me::terraingraph

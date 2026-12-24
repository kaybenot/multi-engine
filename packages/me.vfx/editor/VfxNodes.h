#pragma once
// The VFX Graph's nodes. A .vfx graph is a shader graph (shadergraph::Graph: nodes, links, a
// blackboard of properties) with three kinds of nodes:
//
//   contexts   what happens to the particles of a system, top to bottom, linked by Flow:
//                Event -> Spawn (CPU: how many, when) -> Initialize (GPU: new particles)
//                -> Update (GPU: every frame) -> Output Quad / Mesh / Light (drawing, lights)
//   blocks     stacked inside a context, run in order (Set Attribute, Position: Sphere,
//              Gravity, Turbulence, Collide with Depth Buffer, Color over Life, ...)
//   operators  free nodes whose values feed blocks and outputs: every Shader Graph node (math,
//              noise, textures, ...) plus VFX ones (Get Attribute, Random, Sample Curve, ...)
//
// Generated code sees, besides what shader graph nodes see (IN: an MEGraphInput):
//   P      the particle (VfxParticle: position, velocity, age, lifetime, color, alpha, size, ...)
//   S      Initialize only: the source (an event's / a parent particle's attributes, spawn index)
//   SEED   a random seed (per particle; Update: also per frame)
//   dt     seconds of this step
//   alive  Update only: false = the particle dies
//   collided  Update only: 1 when a collision block hit something this frame
#include <cstdint>
#include <string>
#include <vector>

#include "Graph.h"
#include "me/core/Curve.h"
#include "NodeLibrary.h"

namespace me::vfxgraph {

using shadergraph::Graph;
using shadergraph::Node;
using shadergraph::NodeId;
using shadergraph::PortType;

enum class ContextKind : uint8_t { None, Event, Spawn, Initialize, Update, OutputQuad, OutputMesh, OutputLight, OutputStrip };
ContextKind contextKind(const std::string& type);
inline bool isOutput(ContextKind k) {
    return k == ContextKind::OutputQuad || k == ContextKind::OutputMesh || k == ContextKind::OutputLight || k == ContextKind::OutputStrip;
}
const char* contextTitle(ContextKind k);

// Which contexts a block may be in (bits); 0 = not a block.
enum BlockContext : uint8_t { kSpawnBlock = 1, kInitBlock = 2, kUpdateBlock = 4, kOutputBlock = 8 };
uint8_t blockContexts(const std::string& type);
bool isBlock(const std::string& type);
uint8_t contextBit(ContextKind k);  // the BlockContext bit of a context (outputs: kOutputBlock)

// The standard attributes of a particle (Set / Get Attribute).
struct Attribute {
    const char* name;   // in code: P.<name>
    const char* label;  // shown
    PortType type;
    float value[4];     // default of a new particle
    bool color = false; // edited as a color (sRGB)
    bool readOnly = false;
};
const std::vector<Attribute>& attributes();
const Attribute* findAttribute(const std::string& name);

// Curves and gradients written into node options (texts). A curve is "0:0, 0.3:1, 1:0" (time:value, easing in and out
// between them) or, when it is more than that, the JSON of me::Curve; a gradient is "0:1 1 1 1, 1:1 0.5 0 0"
// (time:r g b a, sRGB). parse* never fail: bad keys are skipped, no keys at all are a constant 1.
using me::Curve;
struct GradientKey {
    float t = 0;
    float c[4] = {1, 1, 1, 1};
};
Curve parseCurve(const std::string& text);
std::string formatCurve(const Curve& curve);
std::vector<GradientKey> parseGradient(const std::string& text);
std::string formatGradient(const std::vector<GradientKey>& keys);
void evaluateGradient(const std::vector<GradientKey>& keys, float t, float out[4]);
// A Slang function evaluating a curve / gradient (gradients: colors converted to linear).
std::string curveFunction(const std::string& name, const Curve& curve);
std::string gradientFunction(const std::string& name, const std::vector<GradientKey>& keys);

// Registers the VFX nodes into the node library (once; kept when project nodes change).
void registerVfxNodes(shadergraph::NodeLibrary& lib);

// Options of contexts and blocks that are numbers kept as text ("1024", "0 1 0"): the editor
// shows them as number fields.
bool isNumericOption(const shadergraph::OptionDef& option);

}  // namespace me::vfxgraph

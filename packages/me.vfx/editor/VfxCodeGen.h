#pragma once
// VFX Graph -> Slang. Every particle system (an Initialize context with the Update and outputs
// linked after it) becomes:
//   - a simulation file: VfxParticle (only the attributes the graph uses are stored), the
//     Initialize and Update contexts as functions, entry points csInit / csUpdate
//     (shaders/lib/me_vfx_sim.slang); Output Particle Light contexts are part of Update
//   - per quad / mesh output a file drawn like a material: its blocks per particle (vertex
//     stage) and its surface (fragment stage), entry points vsMain / psMain
//     (shaders/lib/me_vfx_output.slang)
// plus the spawn programs (CPU) and the effect's properties. Every file shares one property
// block (the blackboard + textures picked on nodes): the simulation and the outputs read the
// same values. VfxCompiler.h turns the files into SPIR-V.
#include <string>
#include <utility>
#include <vector>

#include "CodeGen.h"
#include "VfxGraph.h"
#include "me/rendering/VfxEffect.h"

namespace me::vfxgraph {

// The context code is being generated for (node code reads it, e.g. Source Attribute). Per thread.
ContextKind& currentContext();
// A custom attribute's name as an identifier ("my value" -> "my_value").
std::string customAttributeName(const std::string& name);

struct GeneratedFile {
    std::string name;                 // "Sparks.sim", "Sparks.output1", "properties"
    std::string source;
    std::vector<std::string> entries; // with stages: csInit:compute, vsMain:vertex, ...
    std::vector<std::pair<int, NodeId>> nodeLines;  // 1-based first line of each node's code
    int system = -1;                  // -1: the property shader
    int output = -1;                  // -1: the simulation
    NodeId nodeAtLine(int line) const;
};

struct VfxCodeGenResult {
    vfx::CompiledEffect effect;       // everything but the SPIR-V
    std::vector<GeneratedFile> files;
    std::vector<shadergraph::CodeGenError> errors;
    std::vector<NodeId> systemContexts;  // the Initialize context of each system
    bool ok() const { return errors.empty(); }
};

VfxCodeGenResult generateEffect(const VfxDocument& doc, const shadergraph::CodeGenOptions& options);

}  // namespace me::vfxgraph

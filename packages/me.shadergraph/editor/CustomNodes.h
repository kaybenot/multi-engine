#pragma once
// Custom nodes written in Slang.
//
// 1. The Custom Function node: inputs/outputs typed as a parameter list ("float3 A, float B")
//    and a body, or a function from a .slang file.
// 2. Node libraries: any .slang file in the project's Assets whose functions are marked like
//    this shows up in the node menu under "Custom/...", with the parameters as ports:
//
//      // @node Effects/Dissolve: Burns the surface away along a noise edge.
//      float4 Dissolve(float4 Color, float Noise, float Amount /*= 0.5*/, out float Mask)
//      { ... }
//
//    Parameters become inputs ("/*= value*/" sets the node's default), "out" parameters and a
//    non-void return value ("Out") become outputs. The file may #include "me_core.slang" (engine values,
//    transforms) and "me_nodes.slang" (noise, blend modes, ...).
#include <array>
#include <filesystem>
#include <string>
#include <vector>

#include "NodeLibrary.h"
#include "me/assets/AssetDatabase.h"

namespace me::shadergraph {

struct CustomParam {
    PortType type = PortType::Float;
    std::string name;
    std::array<float, 4> value{0, 0, 0, 0};
    bool output = false;
    std::string error;
};

// "float3 A, float B = 0.5, out float3 C" (Sampler2D / Texture2D = a texture input)
std::vector<CustomParam> parseParameters(const std::string& list);
PortType parseType(const std::string& type, bool* ok = nullptr);

// The @node functions of the project's .slang files (see above), then the project's subgraphs
// (Subgraph.h: loads them into the SubgraphLibrary).
std::vector<NodeDef> scanNodeLibraries(const AssetDatabase& assets, std::vector<std::string>* problems = nullptr);
// The same for one file's text (tests); `path` is what the generated code #includes.
std::vector<NodeDef> parseNodeLibrary(const std::string& text, const std::string& path, const std::string& idPrefix,
                                      std::vector<std::string>* problems = nullptr);

}  // namespace me::shadergraph

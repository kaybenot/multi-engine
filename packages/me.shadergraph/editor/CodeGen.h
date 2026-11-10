#pragma once
// Shader graph -> Slang source. The generated file defines sgVertex() / sgSurface() and includes
// the engine's entry points (shaders/lib/me_graph_main.slang), so a graph never has to deal with
// bindings or the object -> clip transform. Compiler.h turns the source into SPIR-V.
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "Graph.h"
#include "me/assets/Material.h"

namespace me::shadergraph {

struct CodeGenOptions {
    std::string name;  // shown in the generated file and the compiled shader
    // Generate a preview of this node's first output (unlit) instead of the master nodes.
    NodeId previewNode = kNoNode;
    // Path of an asset (custom function files); empty if unknown.
    std::function<std::filesystem::path(uint64_t)> assetPath;
    // Editor previews: values typed into unconnected node inputs become hidden material
    // properties ("_Live<node>_<input>") instead of literals, so editing them only updates the
    // material block - no recompile. Saved shaders use literals.
    bool liveConstants = false;
};

// Reference of the hidden property of a live constant, and back (false if not one).
std::string liveReference(NodeId node, int input);
bool parseLiveReference(const std::string& reference, NodeId& node, int& input);
// Current value of a node's unconnected input as the shader sees it (colors in linear).
bool liveConstantValue(const Graph& graph, NodeId node, int input, std::array<float, 4>& out);
// Material values for a preview compiled with liveConstants: the graph's current property
// defaults, live constants and inline textures, for every property of `shader`.
MaterialFile livePreviewValues(const Graph& graph, const CompiledShader& shader);

struct CodeGenError {
    NodeId node = kNoNode;  // kNoNode: the graph as a whole
    std::string message;
};

struct CodeGenResult {
    std::string source;
    CompiledShader shader;  // name, render state, properties, block size (no SPIR-V yet)
    std::vector<CodeGenError> errors;
    std::vector<std::pair<int, NodeId>> nodeLines;  // 1-based first line of each node's code
    bool ok() const { return errors.empty(); }
    NodeId nodeAtLine(int line) const;  // the node whose code contains this line
};

CodeGenResult generate(const Graph& graph, const CodeGenOptions& options);

// Helpers shared with the node definitions.
std::string floatLiteral(float v);
std::string literal(PortType type, const std::array<float, 4>& v);
std::string convert(const std::string& expr, PortType from, PortType to);

}  // namespace me::shadergraph

#pragma once
// Shader graph -> SPIR-V: generates the Slang source (CodeGen.h) and runs slangc on it, once
// per stage. Errors from slangc are mapped back to the node whose code caused them.
//
// The editor compiles graphs in two situations:
//   - importing: Assets/X.shadergraph -> Library/Imported/<id>.shader (what materials and games use)
//   - editing: the Shader Graph window compiles in the background for its previews
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "me/core/SerialJobs.h"
#include "CodeGen.h"
#include "Graph.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Material.h"

namespace me::shadergraph {

struct CompileResult {
    bool ok = false;
    CompiledShader shader;             // with SPIR-V when ok
    std::vector<CodeGenError> errors;  // code generation + slangc errors (by node when known)
    std::string source;                // the generated Slang (for "Show generated code")
    uint64_t tag = 0;                  // BackgroundCompiler: what the request was tagged with
};

// Where slangc and the engine's shader library are (set up by the build).
std::filesystem::path slangcPath();
std::filesystem::path shaderLibraryDir();

// Blocking. `workDir` keeps the generated .slang and the .spv files (Library/ShaderGraph).
CompileResult compileGraph(const Graph& graph, const CodeGenOptions& options, const std::filesystem::path& workDir,
                           const std::string& baseName);

// Compiles shader graph assets whose Library/Imported/<id>.shader is missing or older than the
// graph (or everything with force). Returns the ids that changed.
std::vector<AssetId> importOutdatedGraphs(AssetDatabase& assets, bool force);
// Compiles one graph asset into its imported .shader file.
bool importGraph(AssetDatabase& assets, const AssetInfo& info, std::vector<CodeGenError>* errors = nullptr);

// One compilation at a time in the background (the process's job system); a newer request replaces a waiting one.
class BackgroundCompiler {
public:
    ~BackgroundCompiler();
    void request(const Graph& graph, const CodeGenOptions& options, const std::filesystem::path& workDir, const std::string& baseName,
                 uint64_t tag = 0);
    // The newest finished result (once). False while nothing new is ready.
    bool poll(CompileResult& out);
    bool busy() const { return busy_; }

private:
    struct Job {
        Graph graph;
        CodeGenOptions options;
        std::filesystem::path workDir;
        std::string baseName;
        uint64_t tag = 0;
    };
    void run();
    std::mutex mutex_;
    std::unique_ptr<Job> pending_;
    std::unique_ptr<CompileResult> done_;
    std::atomic<bool> busy_{false};
    SerialJobs jobs_;  // (the last member: destroyed first, after the compilation that runs)
};

}  // namespace me::shadergraph

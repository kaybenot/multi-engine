#pragma once
// VFX Graph -> CompiledEffect: generates the Slang files (VfxCodeGen.h) and runs slangc on each
// (in parallel; one SPIR-V module per file with all its entry points). Errors from slangc are
// mapped back to the node whose code caused them.
//
//   importing: Assets/X.vfx -> Library/Imported/<id>.vfxc (what VisualEffect components play)
//   editing:   the VFX Graph window compiles in the background for its preview
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "me/core/SerialJobs.h"
#include "VfxCodeGen.h"
#include "me/assets/AssetDatabase.h"

namespace me::vfxgraph {

// slangc and the shader libraries a compiled effect includes, in include order (set up by the build):
// the VFX library of this package (shaders/lib: me_vfx*.slang), then the renderer's (me_core, me_lighting...).
std::filesystem::path vfxSlangcPath();
std::vector<std::filesystem::path> vfxShaderLibraryDirs();

struct VfxCompileResult {
    bool ok = false;
    vfx::CompiledEffect effect;                    // with SPIR-V when ok
    std::vector<shadergraph::CodeGenError> errors; // by node when known
    std::vector<GeneratedFile> files;              // the generated Slang ("Show generated code")
    uint64_t tag = 0;
};

// Blocking. `workDir` keeps the generated .slang and .spv files (Library/VfxGraph).
VfxCompileResult compileEffect(const VfxDocument& doc, const shadergraph::CodeGenOptions& options, const std::filesystem::path& workDir,
                               const std::string& baseName);

// Compiles one .vfx asset into Library/Imported/<id>.vfxc.
bool importEffect(AssetDatabase& assets, const AssetInfo& info, std::vector<shadergraph::CodeGenError>* errors = nullptr);
// Effects whose .vfxc is missing or older than the .vfx or either shader library (or
// all with force). Returns the ids that changed.
std::vector<AssetId> importOutdatedEffects(AssetDatabase& assets, bool force);

// One compilation at a time in a background thread; a newer request replaces a waiting one.
class VfxBackgroundCompiler {
public:
    ~VfxBackgroundCompiler();
    void request(const VfxDocument& doc, const shadergraph::CodeGenOptions& options, const std::filesystem::path& workDir,
                 const std::string& baseName, uint64_t tag = 0);
    bool poll(VfxCompileResult& out);  // the newest finished result (once)
    bool busy() const { return busy_; }

private:
    struct Job {
        VfxDocument doc;
        shadergraph::CodeGenOptions options;
        std::filesystem::path workDir;
        std::string baseName;
        uint64_t tag = 0;
    };
    void run();
    std::mutex mutex_;
    std::unique_ptr<Job> pending_;
    std::unique_ptr<VfxCompileResult> done_;
    std::atomic<bool> busy_{false};
    SerialJobs jobs_;  // (the last member: destroyed first, after the compilation that runs)
};

}  // namespace me::vfxgraph

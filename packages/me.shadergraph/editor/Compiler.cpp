#include "Compiler.h"

#include <fstream>
#include <future>
#include <map>
#include <regex>
#include <sstream>

#include "me/core/Log.h"
#include "me/editor/Platform.h"
#include "Subgraph.h"

namespace me::shadergraph {
namespace fs = std::filesystem;

std::filesystem::path slangcPath() {
    // An installed engine carries the compiler in bin/slang (see cmake/Sdk.cmake).
    if (const fs::path installed = editor::installedEngineDir(); !installed.empty()) {
#ifdef _WIN32
        return installed / "bin" / "slang" / "slangc.exe";
#else
        return installed / "bin" / "slang" / "slangc";
#endif
    }
#ifdef ME_SLANGC
    return editor::pathFromUtf8(ME_SLANGC);
#else
    return "slangc";
#endif
}

std::filesystem::path shaderLibraryDir() {
    if (const fs::path installed = editor::installedEngineDir(); !installed.empty())
        return installed / "packages" / "me.render.universal" / "shaders" / "lib";
#ifdef ME_SHADER_LIB_DIR
    return editor::pathFromUtf8(ME_SHADER_LIB_DIR);
#else
    return {};
#endif
}

namespace {

bool readWords(const fs::path& path, std::vector<uint32_t>& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const size_t size = static_cast<size_t>(in.tellg());
    if (size == 0) return false;
    out.assign((size + 3) / 4, 0u);  // SPIR-V words, or WGSL text padded with zeros
    in.seekg(0);
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    return static_cast<bool>(in);
}

// slangc reports "error[E123]: message" followed by " --> file:line:col". Errors in the
// generated file are attributed to the node whose code is on that line.
void parseDiagnostics(const std::string& log, const std::string& sourceName, const CodeGenResult& gen, std::vector<CodeGenError>& out) {
    static const std::regex location(R"(-->\s*(.+):(\d+):(\d+))");
    std::istringstream in(log);
    std::string line, message;
    bool anyError = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("error", 0) == 0) {
            const size_t colon = line.find("]: ");
            message = colon != std::string::npos ? line.substr(colon + 3) : line;
            anyError = true;
            continue;
        }
        std::smatch m;
        if (!message.empty() && std::regex_search(line, m, location)) {
            const std::string file = m[1].str();
            const int lineNumber = std::atoi(m[2].str().c_str());
            CodeGenError e;
            if (file.find(sourceName) != std::string::npos) {
                e.node = gen.nodeAtLine(lineNumber);
                e.message = message;
            } else {
                e.message = message + " (" + fs::path(file).filename().string() + ":" + m[2].str() + ")";
            }
            out.push_back(e);
            message.clear();
        }
    }
    if (!message.empty()) out.push_back({kNoNode, message});
    if (!anyError && out.empty()) {
        std::string first = log.substr(0, 400);
        out.push_back({kNoNode, first.empty() ? std::string("slangc failed") : first});
    }
}

}  // namespace

CompileResult compileGraph(const Graph& graph, const CodeGenOptions& options, const fs::path& workDir, const std::string& baseName) {
    CompileResult result;
    CodeGenResult gen = generate(graph, options);
    result.source = gen.source;
    result.shader = gen.shader;
    result.errors = gen.errors;
    if (!gen.ok()) return result;

    std::error_code ec;
    fs::create_directories(workDir, ec);
    const fs::path source = workDir / (baseName + ".slang");
    {
        std::ofstream out(source, std::ios::trunc);
        out << gen.source;
        if (!out) {
            result.errors.push_back({kNoNode, "cannot write " + editor::pathToUtf8(source)});
            return result;
        }
    }
    const fs::path slangc = slangcPath();
    const fs::path lib = shaderLibraryDir();
    // vsMain + psMain; graphs with alpha clip or silhouettes also get psShadow (clips the shadow maps the same way), lit opaque ones psGBuffer.
    // Every stage three times: for the Full tier, for the Compat tier (SPIR-V 1.3, ME_TIER_COMPAT=1)
    // and for WebGPU (WGSL, ME_TIER_COMPAT=1 ME_BACKEND_WEBGPU=1); the slangc runs go in parallel. Graphs with textures a
    // fourth time: the Full tier's stages with the textures from the renderer's table (not the graph editor's previews).
    const bool shadowStage = result.shader.state.clips() && !result.shader.state.transparent && options.previewNode == kNoNode;
    // lit opaque mesh graphs also get psGBuffer: their surface into the G-buffer of a deferred lighting path
    // (shaders/lib/me_gbuffer.slang, package me.render.deferred)
    const ShaderRenderState& state = result.shader.state;
    const bool gbufferStage = graph.settings.model == MaterialModel::Lit && !state.transparent && !state.fullScreen && state.vertexSource == 0 &&
                              options.previewNode == kNoNode;
    std::vector<int> stages = {0, 1};
    if (shadowStage) stages.push_back(2);
    if (gbufferStage) stages.push_back(3);
    struct Run {
        int code = 0;
        std::string log;
    };
    std::vector<std::future<Run>> jobs;
    std::vector<std::pair<fs::path, std::vector<uint32_t>*>> outputs;
    const bool table = !options.liveConstants && options.previewNode == kNoNode && result.shader.find(std::string(kTextureIndicesReference) + "0");
    for (int variant = 0; variant < (table ? 4 : 3); ++variant)
        for (int stage : stages) {
            const std::string entry = stage == 0 ? "vsMain" : stage == 1 ? "psMain" : stage == 2 ? "psShadow" : "psGBuffer";
            const char* suffix = variant == 3 ? ".table.spv" : variant == 2 ? ".wgsl" : variant == 1 ? ".compat.spv" : ".spv";
            const fs::path spv = workDir / (baseName + "." + entry + suffix);
            fs::remove(spv, ec);
            const char* target = variant == 3   ? " -target spirv -D ME_TEXTURE_TABLE=1"
                                 : variant == 2 ? " -target wgsl -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1"
                                 : variant == 1 ? " -target spirv -profile spirv_1_3 -D ME_TIER_COMPAT=1"
                                                : " -target spirv";
            // (what textures of the renderer's a browser's shader has room for beside its own: me_tier.slang)
            const std::string textures = " -D ME_MATERIAL_TEXTURES=" + std::to_string(result.shader.textureCount);
            std::string command = editor::quoted(slangc) + " " + editor::quoted(source) + " -I " + editor::quoted(lib) + target + (variant == 2 ? textures : "") +
                                  " -fvk-use-entrypoint-name -entry " + entry +
                                  " -stage " + (stage == 0 ? "vertex" : "fragment") + " -o " + editor::quoted(spv);
            CompiledShader& s = result.shader;
            std::vector<uint32_t>* const full[4] = {&s.vertexSpirv, &s.fragmentSpirv, &s.shadowSpirv, &s.gbufferSpirv};
            std::vector<uint32_t>* const compat[4] = {&s.compatVertexSpirv, &s.compatFragmentSpirv, &s.compatShadowSpirv, &s.compatGBufferSpirv};
            std::vector<uint32_t>* const wgsl[4] = {&s.wgslVertex, &s.wgslFragment, &s.wgslShadow, &s.wgslGBuffer};
            std::vector<uint32_t>* const tables[4] = {&s.tableVertexSpirv, &s.tableFragmentSpirv, &s.tableShadowSpirv, &s.tableGBufferSpirv};
            outputs.push_back({spv, variant == 3 ? tables[stage] : variant == 2 ? wgsl[stage] : variant == 1 ? compat[stage] : full[stage]});
            jobs.push_back(std::async(std::launch::async, [command] {
                Run r;
                r.code = editor::runCaptured(command, [&](std::string_view l) {
                    r.log += l;
                    r.log += '\n';
                });
                return r;
            }));
        }
    bool ok = true;
    for (size_t i = 0; i < jobs.size(); ++i) {
        const Run r = jobs[i].get();
        if (!ok) continue;  // one stage's errors are enough (the others say the same)
        if (r.code != 0 || !readWords(outputs[i].first, *outputs[i].second)) {
            parseDiagnostics(r.log, source.filename().string(), gen, result.errors);
            ok = false;
        }
    }
    if (!ok) return result;
    result.ok = true;
    return result;
}

bool importGraph(AssetDatabase& assets, const AssetInfo& info, std::vector<CodeGenError>* errors) {
    Graph graph;
    std::string error;
    if (!loadGraph(info.path, graph, &error)) {
        logError("shader graph {}: {}", info.relative, error);
        if (errors) errors->push_back({kNoNode, error});
        return false;
    }
    CodeGenOptions options;
    options.name = editor::pathToUtf8(info.path.stem());
    options.assetPath = [&assets](uint64_t id) {
        const AssetInfo* a = assets.find(id);
        return a ? a->path : fs::path();
    };
    CompileResult r = compileGraph(graph, options, assets.libraryDir() / "ShaderGraph", AssetDatabase::idToString(info.id));
    if (errors) *errors = r.errors;
    if (!r.ok) {
        for (const CodeGenError& e : r.errors)
            logError("shader graph {}: {}{}", info.relative, e.node ? "node " + std::to_string(e.node) + ": " : std::string(), e.message);
        return false;
    }
    if (!writeCompiledShader(assets.importedPath(info.id, ".shader"), r.shader, &error)) {
        logError("shader graph {}: {}", info.relative, error);
        return false;
    }
    logInfo("shader graph: {} ({} properties, {} textures)", info.relative, r.shader.properties.size(), r.shader.textureCount);
    return true;
}

std::vector<AssetId> importOutdatedGraphs(AssetDatabase& assets, bool force) {
    std::vector<AssetId> changed;
    // A newer engine shader library (new bindings, lighting) makes every compiled graph outdated.
    fs::file_time_type library{};
    std::error_code libError;
    for (const auto& entry : fs::directory_iterator(shaderLibraryDir(), libError))
        if (entry.path().extension() == ".slang") library = std::max(library, entry.last_write_time(libError));
    // Subgraphs are copied into the graphs that use them: a changed subgraph outdates those graphs.
    std::map<AssetId, fs::file_time_type> subgraphTimes;
    fs::file_time_type newestSubgraph{};
    for (const AssetInfo* info : assets.all())
        if (info->type == AssetType::ShaderGraph && info->path.extension() == ".shadersubgraph") {
            std::error_code ec;
            const auto t = fs::last_write_time(info->path, ec);
            subgraphTimes[info->id] = t;
            newestSubgraph = std::max(newestSubgraph, t);
        }
    for (const AssetInfo* info : assets.all()) {
        if (info->type != AssetType::ShaderGraph) continue;
        const fs::path target = assets.importedPath(info->id, ".shader");
        std::error_code ec;
        bool outdated = force || !fs::exists(target, ec);
        if (!outdated) {
            const auto built = fs::last_write_time(target, ec);
            outdated = fs::last_write_time(info->path, ec) > built || library > built;
            Graph graph;
            if (!outdated && newestSubgraph > built && loadGraph(info->path, graph))
                for (AssetId used : subgraphsUsed(graph))
                    if (auto it = subgraphTimes.find(used); it != subgraphTimes.end() && it->second > built) outdated = true;
        }
        if (outdated && importGraph(assets, *info)) changed.push_back(info->id);
    }
    return changed;
}

// ------------------------------------------------------------------------------------ background

BackgroundCompiler::~BackgroundCompiler() { jobs_.wait(); }

void BackgroundCompiler::request(const Graph& graph, const CodeGenOptions& options, const fs::path& workDir, const std::string& baseName,
                                 uint64_t tag) {
    {
        std::lock_guard lock(mutex_);
        pending_ = std::make_unique<Job>(Job{graph, options, workDir, baseName, tag});
    }
    if (!busy_.exchange(true)) jobs_.run([this] { run(); });
}

void BackgroundCompiler::run() {
    for (;;) {
        std::unique_ptr<Job> job;
        {
            std::lock_guard lock(mutex_);
            job = std::move(pending_);
            if (!job) {
                busy_ = false;
                return;
            }
        }
        auto result = std::make_unique<CompileResult>(compileGraph(job->graph, job->options, job->workDir, job->baseName));
        result->tag = job->tag;
        std::lock_guard lock(mutex_);
        done_ = std::move(result);
    }
}

bool BackgroundCompiler::poll(CompileResult& out) {
    std::lock_guard lock(mutex_);
    if (!done_) return false;
    out = std::move(*done_);
    done_.reset();
    return true;
}

}  // namespace me::shadergraph

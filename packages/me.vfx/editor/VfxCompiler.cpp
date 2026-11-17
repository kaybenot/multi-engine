#include "VfxCompiler.h"

#include <fstream>
#include <future>
#include <regex>
#include <sstream>

#include "me/core/Log.h"
#include "me/editor/Platform.h"

namespace me::vfxgraph {
namespace fs = std::filesystem;
using shadergraph::CodeGenError;
using shadergraph::kNoNode;

fs::path vfxSlangcPath() {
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

fs::path vfxShaderLibraryDir() {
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
    if (size == 0 || size % 4) return false;
    out.resize(size / 4);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    return static_cast<bool>(in);
}

// slangc: "error[E123]: message" then " --> file:line:col". Lines of a generated file belong to
// the node whose code is there.
void parseDiagnostics(const std::string& log, const std::string& sourceName, const GeneratedFile& file, std::vector<CodeGenError>& out) {
    static const std::regex location(R"(-->\s*(.+):(\d+):(\d+))");
    std::istringstream in(log);
    std::string line, message;
    const size_t before = out.size();
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("error", 0) == 0) {
            if (!message.empty()) out.push_back({kNoNode, message});
            const size_t colon = line.find("]: ");
            message = colon != std::string::npos ? line.substr(colon + 3) : line;
            continue;
        }
        std::smatch m;
        if (!message.empty() && std::regex_search(line, m, location)) {
            const std::string where = m[1].str();
            const int lineNumber = std::atoi(m[2].str().c_str());
            CodeGenError e;
            if (where.find(sourceName) != std::string::npos) {
                e.node = file.nodeAtLine(lineNumber);
                e.message = message;
            } else {
                e.message = message + " (" + fs::path(where).filename().string() + ":" + m[2].str() + ")";
            }
            out.push_back(e);
            message.clear();
        }
    }
    if (!message.empty()) out.push_back({kNoNode, message});
    if (out.size() == before) {
        const std::string first = log.substr(0, 400);
        out.push_back({kNoNode, first.empty() ? std::string("slangc failed on ") + file.name : first});
    }
}

struct FileResult {
    std::vector<uint32_t> words;
    std::vector<CodeGenError> errors;
};

// compat: the Compat tier's variant (SPIR-V 1.3, ME_TIER_COMPAT=1)
FileResult compileFile(const GeneratedFile& file, const fs::path& workDir, const std::string& baseName, bool compat) {
    FileResult r;
    std::string stem = baseName + "." + file.name + (compat ? ".compat" : "");
    for (char& c : stem)
        if (c == ' ' || c == '/' || c == '\\' || c == ':') c = '_';
    const fs::path source = workDir / (stem + ".slang");
    const fs::path spv = workDir / (stem + ".spv");
    {
        std::ofstream out(source, std::ios::trunc);
        out << file.source;
        if (!out) {
            r.errors.push_back({kNoNode, "cannot write " + editor::pathToUtf8(source)});
            return r;
        }
    }
    std::error_code ec;
    fs::remove(spv, ec);
    std::string command = editor::quoted(vfxSlangcPath()) + " " + editor::quoted(source) + " -I " +
                          editor::quoted(vfxShaderLibraryDir()) + " -target spirv -fvk-use-entrypoint-name";
    if (compat) command += " -profile spirv_1_3 -D ME_TIER_COMPAT=1";
    for (const std::string& entry : file.entries) {
        const size_t colon = entry.find(':');
        command += " -entry " + entry.substr(0, colon) + " -stage " + entry.substr(colon + 1);
    }
    command += " -o " + editor::quoted(spv);
    std::string log;
    const int code = editor::runCaptured(command, [&](std::string_view l) {
        log += l;
        log += '\n';
    });
    if (code != 0 || !readWords(spv, r.words)) {
        r.words.clear();
        parseDiagnostics(log, source.filename().string(), file, r.errors);
    }
    return r;
}

}  // namespace

VfxCompileResult compileEffect(const VfxDocument& doc, const shadergraph::CodeGenOptions& options, const fs::path& workDir,
                               const std::string& baseName) {
    VfxCompileResult result;
    VfxCodeGenResult gen = generateEffect(doc, options);
    result.effect = std::move(gen.effect);
    result.errors = std::move(gen.errors);
    result.files = gen.files;
    if (!result.errors.empty()) return result;

    std::error_code ec;
    fs::create_directories(workDir, ec);
    // every file is its own slangc run, once per tier (Full, Compat): in parallel
    std::vector<std::future<FileResult>> jobs;
    jobs.reserve(gen.files.size() * 2);
    for (int compat = 0; compat < 2; ++compat)
        for (const GeneratedFile& file : gen.files)
            jobs.push_back(std::async(std::launch::async, [&file, &workDir, &baseName, compat] { return compileFile(file, workDir, baseName, compat != 0); }));
    for (size_t i = 0; i < jobs.size(); ++i) {
        FileResult r = jobs[i].get();
        const bool compat = i >= gen.files.size();
        const GeneratedFile& file = gen.files[i % gen.files.size()];
        if (!r.errors.empty()) {
            // the Compat run reports the same errors as the Full one (or only says what Compat lacks)
            if (!compat || result.errors.empty()) result.errors.insert(result.errors.end(), r.errors.begin(), r.errors.end());
            continue;
        }
        if (file.system < 0) {
            (compat ? result.effect.propertyShader.compatVertexSpirv : result.effect.propertyShader.vertexSpirv) = r.words;
            (compat ? result.effect.propertyShader.compatFragmentSpirv : result.effect.propertyShader.fragmentSpirv) = std::move(r.words);
            continue;
        }
        if (file.system >= static_cast<int>(result.effect.systems.size())) continue;
        vfx::EffectSystem& system = result.effect.systems[static_cast<size_t>(file.system)];
        if (file.output < 0) {
            (compat ? system.initSpirvCompat : system.initSpirv) = r.words;
            (compat ? system.updateSpirvCompat : system.updateSpirv) = std::move(r.words);
        } else if (file.output < static_cast<int>(system.outputs.size())) {
            CompiledShader& shader = system.outputs[static_cast<size_t>(file.output)].shader;
            (compat ? shader.compatVertexSpirv : shader.vertexSpirv) = r.words;
            (compat ? shader.compatFragmentSpirv : shader.fragmentSpirv) = std::move(r.words);
        }
    }
    result.ok = result.errors.empty();
    return result;
}

bool importEffect(AssetDatabase& assets, const AssetInfo& info, std::vector<CodeGenError>* errors) {
    VfxDocument doc;
    std::string error;
    if (!loadDocument(info.path, doc, &error)) {
        logError("visual effect {}: {}", info.relative, error);
        if (errors) errors->push_back({kNoNode, error});
        return false;
    }
    shadergraph::CodeGenOptions options;
    options.name = editor::pathToUtf8(info.path.stem());
    options.assetPath = [&assets](uint64_t id) {
        const AssetInfo* a = assets.find(id);
        return a ? a->path : fs::path();
    };
    VfxCompileResult r = compileEffect(doc, options, assets.libraryDir() / "VfxGraph", AssetDatabase::idToString(info.id));
    if (errors) *errors = r.errors;
    if (!r.ok) {
        for (const CodeGenError& e : r.errors)
            logError("visual effect {}: {}{}", info.relative, e.node ? "node " + std::to_string(e.node) + ": " : std::string(), e.message);
        return false;
    }
    if (!vfx::writeCompiledEffect(assets.importedPath(info.id, ".vfxc"), r.effect, &error)) {
        logError("visual effect {}: {}", info.relative, error);
        return false;
    }
    size_t outputs = 0;
    for (const vfx::EffectSystem& s : r.effect.systems) outputs += s.outputs.size();
    logInfo("visual effect: {} ({} systems, {} outputs, {} properties)", info.relative, r.effect.systems.size(), outputs,
            r.effect.properties.size());
    return true;
}

std::vector<AssetId> importOutdatedEffects(AssetDatabase& assets, bool force) {
    std::vector<AssetId> changed;
    fs::file_time_type library{};
    std::error_code libError;
    for (const auto& entry : fs::directory_iterator(vfxShaderLibraryDir(), libError))
        if (entry.path().extension() == ".slang") library = std::max(library, entry.last_write_time(libError));
    for (const AssetInfo* info : assets.all()) {
        if (info->type != AssetType::VisualEffect) continue;
        const fs::path target = assets.importedPath(info->id, ".vfxc");
        std::error_code ec;
        bool outdated = force || !fs::exists(target, ec);
        if (!outdated) {
            const auto built = fs::last_write_time(target, ec);
            outdated = fs::last_write_time(info->path, ec) > built || library > built;
        }
        if (outdated && importEffect(assets, *info)) changed.push_back(info->id);
    }
    return changed;
}

// ------------------------------------------------------------------------------------ background

VfxBackgroundCompiler::~VfxBackgroundCompiler() {
    if (thread_.joinable()) thread_.join();
}

void VfxBackgroundCompiler::request(const VfxDocument& doc, const shadergraph::CodeGenOptions& options, const fs::path& workDir,
                                    const std::string& baseName, uint64_t tag) {
    {
        std::lock_guard lock(mutex_);
        pending_ = std::make_unique<Job>(Job{doc, options, workDir, baseName, tag});
    }
    if (!busy_.exchange(true)) {
        if (thread_.joinable()) thread_.join();
        thread_ = std::thread([this] { run(); });
    }
}

void VfxBackgroundCompiler::run() {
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
        auto result = std::make_unique<VfxCompileResult>(compileEffect(job->doc, job->options, job->workDir, job->baseName));
        result->tag = job->tag;
        std::lock_guard lock(mutex_);
        done_ = std::move(result);
    }
}

bool VfxBackgroundCompiler::poll(VfxCompileResult& out) {
    std::lock_guard lock(mutex_);
    if (!done_) return false;
    out = std::move(*done_);
    done_.reset();
    return true;
}

}  // namespace me::vfxgraph

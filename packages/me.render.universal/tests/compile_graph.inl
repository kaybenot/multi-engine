// A shader graph made by a test or by render_bench, compiled with the engine's slangc. Included inside an anonymous
// namespace; the includer defines CHECK, ME_TEST_SLANGC and ME_TEST_SHADER_LIB.

// Compiles a graph's generated source with slangc for this device; empty stages when slangc fails.
// ME_TEST_SLANGC_FILE and ME_TEST_SHADER_LIB_DIR (environment) name them where the program runs on another computer than it was built on.
CompiledShader compileGraph(const rhi::Caps& caps, const me::shadergraph::Graph& graph, const std::string& name) {
    using namespace me::shadergraph;
    namespace fs = std::filesystem;
    CodeGenOptions options;
    options.name = name;
    const CodeGenResult gen = generate(graph, options);
    CHECK(gen.ok());
    const fs::path dir = fs::temp_directory_path() / "me_render_tests";
    fs::create_directories(dir);
    const fs::path source = dir / (name + ".slang");
    std::ofstream(source) << gen.source;
    const auto place = [](const char* variable, const char* built) {
        const char* given = std::getenv(variable);
        return std::string(given && *given ? given : built);
    };
    const std::string slangc = place("ME_TEST_SLANGC_FILE", ME_TEST_SLANGC), library = place("ME_TEST_SHADER_LIB_DIR", ME_TEST_SHADER_LIB);
    auto compile = [&](const char* entry, const char* stage, bool table = false) {
        const fs::path out = dir / (name + "." + entry + (table ? ".table" : "") + rhi::shaderFileSuffix(caps));
        std::error_code ec;
        fs::remove(out, ec);  // never a file of an earlier run
        const char* target = caps.backend == rhi::Backend::WebGPU ? " -target wgsl -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1"
                             : caps.tier == rhi::Tier::Compat     ? " -target spirv -profile spirv_1_3 -D ME_TIER_COMPAT=1"
                             : table                              ? " -target spirv -D ME_TEXTURE_TABLE=1"
                                                                  : " -target spirv";
        std::string cmd = "\"" + slangc + "\" \"" + source.string() + "\" -I \"" + library + "\"" + target +
                          " -fvk-use-entrypoint-name -entry " + entry + " -stage " + stage + " -o \"" + out.string() + "\"";
#ifdef _WIN32
        cmd = "\"" + cmd + "\"";  // cmd.exe /c strips the outer quotes
#endif
        if (std::system(cmd.c_str()) != 0) return std::vector<uint32_t>{};
        std::ifstream f(out, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::vector<uint32_t> w((bytes.size() + 3) / 4, 0u);
        if (!bytes.empty()) std::memcpy(w.data(), bytes.data(), bytes.size());
        return w;
    };
    CompiledShader shader = gen.shader;
    shader.vertexSpirv = compile("vsMain", "vertex");
    shader.fragmentSpirv = compile("psMain", "fragment");
    if (gen.shader.state.clips()) shader.shadowSpirv = compile("psShadow", "fragment");
    if (graph.settings.model == MaterialModel::Lit && !graph.settings.isTransparent()) {
        shader.gbufferSpirv = compile("psGBuffer", "fragment");
        CHECK(!shader.gbufferSpirv.empty());
    }
    CHECK(!shader.vertexSpirv.empty() && !shader.fragmentSpirv.empty());
    if (shader.find(std::string(kTextureIndicesReference) + "0") && caps.resourceTables > 0) {  // the textures of all materials in one table
        shader.tableVertexSpirv = compile("vsMain", "vertex", true);
        shader.tableFragmentSpirv = compile("psMain", "fragment", true);
        if (!shader.shadowSpirv.empty()) shader.tableShadowSpirv = compile("psShadow", "fragment", true);
        if (!shader.gbufferSpirv.empty()) shader.tableGBufferSpirv = compile("psGBuffer", "fragment", true);
        CHECK(!shader.tableVertexSpirv.empty() && !shader.tableFragmentSpirv.empty());
    }
    shader.compatVertexSpirv = shader.wgslVertex = shader.vertexSpirv;
    shader.compatFragmentSpirv = shader.wgslFragment = shader.fragmentSpirv;
    shader.compatShadowSpirv = shader.wgslShadow = shader.shadowSpirv;
    shader.compatGBufferSpirv = shader.wgslGBuffer = shader.gbufferSpirv;
    return shader;
}

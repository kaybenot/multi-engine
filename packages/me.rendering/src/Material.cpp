#include "me/assets/Material.h"
#include "me/core/VirtualFiles.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include <nlohmann/json.hpp>

namespace me {
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr uint32_t kShaderMagic = 0x4453454D;  // "MESD"
constexpr uint32_t kShaderVersion = 1;
constexpr uint32_t kCompatTag = 0x54504D43;   // "CMPT": the Compat tier's stages follow
constexpr uint32_t kWgslTag = 0x4C534757;     // "WGSL": the WebGPU stages follow
constexpr uint32_t kTableTag = 0x4C425454;    // "TTBL": the Full tier's stages that read the texture table follow
constexpr uint32_t kGBufferTag = 0x46554247;  // "GBUF": the G-buffer stages follow (Full, Compat, WebGPU)
constexpr uint32_t kTextureMagic = 0x5845544D;  // "MTEX"
constexpr uint32_t kTextureVersion = 1;

const char* const kPropertyTypes[] = {"float", "vector2", "vector3", "vector4", "color", "int", "bool", "texture2d"};
const char* const kTextureDefaults[] = {"white", "black", "gray", "normal"};
const char* const kFilters[] = {"point", "linear", "trilinear"};
const char* const kWraps[] = {"repeat", "clamp", "mirror"};
const char* const kBlends[] = {"alpha", "premultiply", "additive", "multiply"};
const char* const kCulls[] = {"back", "front", "off"};
const char* const kDepthTests[] = {"lessEqual", "less", "equal", "greaterEqual", "greater", "notEqual", "always", "never"};

template <class E, size_t N>
E enumFrom(const json& j, const char* key, const char* const (&names)[N], E fallback) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return fallback;
    const std::string s = it->get<std::string>();
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return static_cast<E>(i);
    return fallback;
}

template <class E, size_t N>
const char* enumName(E value, const char* const (&names)[N]) {
    size_t i = static_cast<size_t>(value);
    return i < N ? names[i] : names[0];
}

float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float linearToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

bool readFile(const fs::path& path, std::vector<char>& bytes, std::string* error) {
    auto in = vfs::open(path);  // loose, or in a game build's content package
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    bytes.resize(static_cast<size_t>(in->size()));
    return in->read(0, bytes.data(), bytes.size()) == bytes.size();
}

struct Reader {
    const std::vector<char>& bytes;
    size_t at = 0;
    bool ok = true;
    bool read(void* out, size_t n) {
        if (!ok || n > bytes.size() - at) return ok = false;
        if (n == 0) return true;  // `out` of an empty vector is null, which memcpy must not get
        std::memcpy(out, bytes.data() + at, n);
        at += n;
        return true;
    }
    uint32_t u32() {
        uint32_t v = 0;
        read(&v, 4);
        return v;
    }
};

void writeU32(std::ofstream& out, uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); }

std::array<float, 4> toArray(const json& j, std::array<float, 4> fallback) {
    if (j.is_number()) return {j.get<float>(), 0, 0, 0};
    if (!j.is_array()) return fallback;
    std::array<float, 4> v{0, 0, 0, 0};
    for (size_t i = 0; i < 4 && i < j.size(); ++i)
        if (j[i].is_number()) v[i] = j[i].get<float>();
    return v;
}

}  // namespace

const char* propertyTypeName(ShaderPropertyType type) { return enumName(type, kPropertyTypes); }

// ------------------------------------------------------------------------------------------------ shader

namespace {

void appendU32(std::vector<uint8_t>& out, uint32_t v) {
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + 4);
}

}  // namespace

std::vector<uint8_t> serializeCompiledShader(const CompiledShader& shader) {
    json meta;
    meta["name"] = shader.name;
    meta["uniformBytes"] = shader.uniformBytes;
    meta["textureCount"] = shader.textureCount;
    const ShaderRenderState& s = shader.state;
    meta["state"] = {{"transparent", s.transparent},          {"blend", enumName(s.blend, kBlends)},
                     {"cull", enumName(s.cull, kCulls)},       {"depthWrite", s.depthWrite},
                     {"depthTest", enumName(s.depthTest, kDepthTests)}, {"alphaClip", s.alphaClip},
                     {"queue", s.queue},                       {"vertexOffset", s.vertexOffset},
                     {"fullScreen", s.fullScreen},             {"vertexSource", s.vertexSource},
                     {"instancedMaterials", s.instancedMaterials}, {"bindPose", s.bindPose}};
    json props = json::array();
    for (const ShaderProperty& p : shader.properties) {
        json j = {{"name", p.name},       {"reference", p.reference}, {"type", enumName(p.type, kPropertyTypes)},
                  {"value", p.value},     {"hdr", p.hdr},             {"slider", p.slider},
                  {"min", p.rangeMin},    {"max", p.rangeMax},        {"exposed", p.exposed},
                  {"offset", p.offset},   {"slot", p.slot}};
        if (p.type == ShaderPropertyType::Texture2D) {
            j["texture"] = AssetDatabase::idToString(p.texture);
            j["default"] = enumName(p.textureDefault, kTextureDefaults);
            j["filter"] = enumName(p.filter, kFilters);
            j["wrap"] = enumName(p.wrap, kWraps);
        }
        props.push_back(std::move(j));
    }
    meta["properties"] = std::move(props);
    const std::string text = meta.dump();

    std::vector<uint8_t> out;
    appendU32(out, kShaderMagic);
    appendU32(out, kShaderVersion);
    appendU32(out, static_cast<uint32_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
    // the shadow fragment stage is optional (older files end after the fragment stage)
    for (const auto* code : {&shader.vertexSpirv, &shader.fragmentSpirv, &shader.shadowSpirv}) {
        appendU32(out, static_cast<uint32_t>(code->size()));
        const auto* p = reinterpret_cast<const uint8_t*>(code->data());
        out.insert(out.end(), p, p + code->size() * 4);
    }
    // the Compat tier's stages: a tagged section after them (files without it still load)
    if (!shader.compatVertexSpirv.empty()) {
        appendU32(out, kCompatTag);
        for (const auto* code : {&shader.compatVertexSpirv, &shader.compatFragmentSpirv, &shader.compatShadowSpirv}) {
            appendU32(out, static_cast<uint32_t>(code->size()));
            const auto* p = reinterpret_cast<const uint8_t*>(code->data());
            out.insert(out.end(), p, p + code->size() * 4);
        }
    }
    if (!shader.wgslVertex.empty()) {
        appendU32(out, kWgslTag);
        for (const auto* code : {&shader.wgslVertex, &shader.wgslFragment, &shader.wgslShadow}) {
            appendU32(out, static_cast<uint32_t>(code->size()));
            const auto* p = reinterpret_cast<const uint8_t*>(code->data());
            out.insert(out.end(), p, p + code->size() * 4);
        }
    }
    if (!shader.gbufferSpirv.empty() || !shader.compatGBufferSpirv.empty() || !shader.wgslGBuffer.empty()) {
        appendU32(out, kGBufferTag);
        for (const auto* code : {&shader.gbufferSpirv, &shader.compatGBufferSpirv, &shader.wgslGBuffer}) {
            appendU32(out, static_cast<uint32_t>(code->size()));
            const auto* p = reinterpret_cast<const uint8_t*>(code->data());
            out.insert(out.end(), p, p + code->size() * 4);
        }
    }
    if (!shader.tableVertexSpirv.empty()) {
        appendU32(out, kTableTag);
        for (const auto* code : {&shader.tableVertexSpirv, &shader.tableFragmentSpirv, &shader.tableShadowSpirv, &shader.tableGBufferSpirv}) {
            appendU32(out, static_cast<uint32_t>(code->size()));
            const auto* p = reinterpret_cast<const uint8_t*>(code->data());
            out.insert(out.end(), p, p + code->size() * 4);
        }
    }
    return out;
}

bool writeCompiledShader(const fs::path& path, const CompiledShader& shader, std::string* error) {
    const std::vector<uint8_t> bytes = serializeCompiledShader(shader);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out && error) *error = "write failed: " + path.string();
    return static_cast<bool>(out);
}

bool deserializeCompiledShader(const uint8_t* data, size_t size, CompiledShader& shader, std::string* error) {
    const std::vector<char> bytes(reinterpret_cast<const char*>(data), reinterpret_cast<const char*>(data) + size);
    Reader r{bytes};
    if (r.u32() != kShaderMagic || r.u32() != kShaderVersion) {
        if (error) *error = "not a compiled shader (or an old version, reimport it)";
        return false;
    }
    std::string text(r.u32(), '\0');
    r.read(text.data(), text.size());
    for (auto* code : {&shader.vertexSpirv, &shader.fragmentSpirv}) {
        code->resize(r.u32());
        r.read(code->data(), code->size() * 4);
    }
    shader.shadowSpirv.clear();
    if (r.ok && r.at + 4 <= bytes.size()) {
        shader.shadowSpirv.resize(r.u32());
        r.read(shader.shadowSpirv.data(), shader.shadowSpirv.size() * 4);
    }
    shader.compatVertexSpirv.clear();
    shader.compatFragmentSpirv.clear();
    shader.compatShadowSpirv.clear();
    shader.wgslVertex.clear();
    shader.wgslFragment.clear();
    shader.wgslShadow.clear();
    shader.gbufferSpirv.clear();
    shader.compatGBufferSpirv.clear();
    shader.wgslGBuffer.clear();
    shader.tableVertexSpirv.clear();
    shader.tableFragmentSpirv.clear();
    shader.tableShadowSpirv.clear();
    shader.tableGBufferSpirv.clear();
    // tagged sections in any order after the stages: CMPT (Compat SPIR-V), WGSL (WebGPU), GBUF (G-buffer stages),
    // TTBL (stages that read the texture table)
    while (r.ok && r.at + 4 <= bytes.size()) {
        const uint32_t tag = r.u32();
        std::vector<uint32_t>* codes[4] = {};
        if (tag == kCompatTag) codes[0] = &shader.compatVertexSpirv, codes[1] = &shader.compatFragmentSpirv, codes[2] = &shader.compatShadowSpirv;
        else if (tag == kWgslTag) codes[0] = &shader.wgslVertex, codes[1] = &shader.wgslFragment, codes[2] = &shader.wgslShadow;
        else if (tag == kGBufferTag) codes[0] = &shader.gbufferSpirv, codes[1] = &shader.compatGBufferSpirv, codes[2] = &shader.wgslGBuffer;
        else if (tag == kTableTag)
            codes[0] = &shader.tableVertexSpirv, codes[1] = &shader.tableFragmentSpirv, codes[2] = &shader.tableShadowSpirv, codes[3] = &shader.tableGBufferSpirv;
        else break;
        for (auto* code : codes) {
            if (!code) continue;
            code->resize(r.u32());
            r.read(code->data(), code->size() * 4);
        }
    }
    if (!r.ok) {
        if (error) *error = "truncated compiled shader";
        return false;
    }
    json meta = json::parse(text, nullptr, false);
    if (meta.is_discarded()) {
        if (error) *error = "broken compiled shader";
        return false;
    }
    shader.name = meta.value("name", "");
    shader.uniformBytes = meta.value("uniformBytes", 16u);
    shader.textureCount = meta.value("textureCount", 0u);
    const json state = meta.value("state", json::object());
    ShaderRenderState& s = shader.state;
    s.transparent = state.value("transparent", false);
    s.blend = enumFrom(state, "blend", kBlends, BlendMode::Alpha);
    s.cull = enumFrom(state, "cull", kCulls, CullMode::Back);
    s.depthWrite = state.value("depthWrite", true);
    s.depthTest = enumFrom(state, "depthTest", kDepthTests, DepthTest::LessEqual);
    s.alphaClip = state.value("alphaClip", false);
    s.queue = state.value("queue", 0);
    s.vertexOffset = state.value("vertexOffset", false);
    s.fullScreen = state.value("fullScreen", false);
    s.vertexSource = state.value("vertexSource", static_cast<uint8_t>(0));
    s.instancedMaterials = state.value("instancedMaterials", false);
    s.bindPose = state.value("bindPose", true);
    shader.properties.clear();
    for (const json& j : meta.value("properties", json::array())) {
        ShaderProperty p;
        p.name = j.value("name", "");
        p.reference = j.value("reference", "");
        p.type = enumFrom(j, "type", kPropertyTypes, ShaderPropertyType::Float);
        p.value = toArray(j.value("value", json()), {0, 0, 0, 0});
        p.hdr = j.value("hdr", false);
        p.slider = j.value("slider", false);
        p.rangeMin = j.value("min", 0.0f);
        p.rangeMax = j.value("max", 1.0f);
        p.exposed = j.value("exposed", true);
        p.offset = j.value("offset", 0u);
        p.slot = j.value("slot", -1);
        p.texture = AssetDatabase::idFromString(j.value("texture", ""));
        p.textureDefault = enumFrom(j, "default", kTextureDefaults, TextureDefault::White);
        p.filter = enumFrom(j, "filter", kFilters, SamplerFilter::Trilinear);
        p.wrap = enumFrom(j, "wrap", kWraps, SamplerWrap::Repeat);
        shader.properties.push_back(std::move(p));
    }
    return !shader.vertexSpirv.empty() && !shader.fragmentSpirv.empty();
}

bool readCompiledShader(const fs::path& path, CompiledShader& shader, std::string* error) {
    std::vector<char> bytes;
    if (!readFile(path, bytes, error)) return false;
    std::string why;
    if (deserializeCompiledShader(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), shader, &why)) return true;
    if (error) *error = why + ": " + path.string();
    return false;
}

// ------------------------------------------------------------------------------------------------ material

const char* builtinMaterialName(uint64_t assetId) {
    switch (static_cast<BuiltinMaterial>(assetId)) {
        case BuiltinMaterial::DefaultLit: return "Default Lit";
        default: return nullptr;
    }
}

bool readMaterialFile(const fs::path& path, MaterialFile& out, std::string* error) {
    vfs::IStream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        if (error) *error = "not a valid material: " + path.string();
        return false;
    }
    out = MaterialFile{};
    out.shader = AssetDatabase::idFromString(j.value("shader", ""));
    const json valuesJson = j.value("values", json::object());
    for (const auto& [key, value] : valuesJson.items()) out.values[key] = toArray(value, {0, 0, 0, 0});
    const json texturesJson = j.value("textures", json::object());
    for (const auto& [key, value] : texturesJson.items())
        if (value.is_string()) out.textures[key] = AssetDatabase::idFromString(value.get<std::string>());
    const std::string missing = j.value("missingPipeline", "");
    out.missingPipeline = missing == "wait" ? 1 : missing == "skip" ? 2 : 0;
    return true;
}

bool writeMaterialFile(const fs::path& path, const MaterialFile& material, std::string* error) {
    json j;
    j["shader"] = AssetDatabase::idToString(material.shader);
    json values = json::object();
    for (const auto& [key, v] : material.values) values[key] = v;
    json textures = json::object();
    for (const auto& [key, id] : material.textures) textures[key] = AssetDatabase::idToString(id);
    j["values"] = std::move(values);
    j["textures"] = std::move(textures);
    if (material.missingPipeline) j["missingPipeline"] = material.missingPipeline == 2 ? "skip" : "wait";
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    out << j.dump(2) << '\n';
    return static_cast<bool>(out);
}

void buildMaterialBlock(const CompiledShader& shader, const MaterialFile* material, std::vector<uint8_t>& out) {
    out.assign(std::max<uint32_t>(16, shader.uniformBytes), 0);
    for (const ShaderProperty& p : shader.properties) {
        if (p.type == ShaderPropertyType::Texture2D || p.offset + 16 > out.size()) continue;
        std::array<float, 4> v = p.value;
        if (material) {
            auto it = material->values.find(p.reference);
            if (it != material->values.end()) v = it->second;
        }
        v = shaderValue(p, v);
        std::memcpy(out.data() + p.offset, v.data(), 16);
    }
}

std::array<float, 4> shaderValue(const ShaderProperty& p, std::array<float, 4> v) {
    switch (p.type) {
        case ShaderPropertyType::Color:
            if (!p.hdr)
                for (int i = 0; i < 3; ++i) v[i] = srgbToLinear(std::clamp(v[i], 0.0f, 1.0f));
            break;
        case ShaderPropertyType::Bool: v[0] = v[0] != 0.0f ? 1.0f : 0.0f; break;
        case ShaderPropertyType::Int: v[0] = std::round(v[0]); break;
        default: break;
    }
    return v;
}

void materialTextures(const CompiledShader& shader, const MaterialFile* material, std::vector<AssetId>& outBySlot) {
    outBySlot.assign(shader.textureCount, 0);
    for (const ShaderProperty& p : shader.properties) {
        if (p.type != ShaderPropertyType::Texture2D || p.slot < 0 || p.slot >= static_cast<int32_t>(outBySlot.size())) continue;
        AssetId id = p.texture;
        if (material) {
            auto it = material->textures.find(p.reference);
            if (it != material->textures.end()) id = it->second;
        }
        outBySlot[static_cast<size_t>(p.slot)] = id;
    }
}

// ------------------------------------------------------------------------------------------------ texture

bool writeTexture(const fs::path& path, const TextureData& texture, std::string* error) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    writeU32(out, kTextureMagic);
    writeU32(out, kTextureVersion);
    writeU32(out, texture.width);
    writeU32(out, texture.height);
    writeU32(out, texture.srgb ? 1u : 0u);
    writeU32(out, static_cast<uint32_t>(texture.mips.size()));
    for (const auto& mip : texture.mips) {
        writeU32(out, static_cast<uint32_t>(mip.size()));
        out.write(reinterpret_cast<const char*>(mip.data()), static_cast<std::streamsize>(mip.size()));
    }
    if (!out && error) *error = "write failed: " + path.string();
    return static_cast<bool>(out);
}

bool readTexture(const fs::path& path, TextureData& texture, std::string* error) {
    std::vector<char> bytes;
    if (!readFile(path, bytes, error)) return false;
    Reader r{bytes};
    if (r.u32() != kTextureMagic || r.u32() != kTextureVersion) {
        if (error) *error = "not a texture (or an old version, reimport it): " + path.string();
        return false;
    }
    texture.width = r.u32();
    texture.height = r.u32();
    texture.srgb = r.u32() != 0;
    const uint32_t mipCount = r.u32();
    if (!r.ok || mipCount > 20 || texture.width == 0 || texture.height == 0 || texture.width > 32768 || texture.height > 32768) {
        if (error) *error = "broken texture: " + path.string();
        return false;
    }
    texture.mips.resize(mipCount);
    uint32_t w = texture.width, h = texture.height;
    for (auto& mip : texture.mips) {
        const uint32_t size = r.u32();
        if (size != w * h * 4) r.ok = false;
        if (!r.ok) break;
        mip.resize(size);
        r.read(mip.data(), size);
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    if (!r.ok || texture.mips.empty()) {
        if (error) *error = "truncated texture: " + path.string();
        return false;
    }
    return true;
}

void generateMips(TextureData& texture) {
    if (texture.mips.empty()) return;
    texture.mips.resize(1);
    uint32_t w = texture.width, h = texture.height;
    // sRGB -> linear lookup for averaging colors correctly
    float toLinear[256];
    for (int i = 0; i < 256; ++i) toLinear[i] = texture.srgb ? srgbToLinear(static_cast<float>(i) / 255.0f) : static_cast<float>(i) / 255.0f;
    auto encode = [&](float v) {
        v = std::clamp(texture.srgb ? linearToSrgb(v) : v, 0.0f, 1.0f);
        return static_cast<uint8_t>(v * 255.0f + 0.5f);
    };
    while (w > 1 || h > 1) {
        const std::vector<uint8_t>& src = texture.mips.back();
        const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        std::vector<uint8_t> dst(static_cast<size_t>(nw) * nh * 4);
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                const uint32_t x0 = std::min(x * 2, w - 1), x1 = std::min(x * 2 + 1, w - 1);
                const uint32_t y0 = std::min(y * 2, h - 1), y1 = std::min(y * 2 + 1, h - 1);
                const uint8_t* p[4] = {&src[(static_cast<size_t>(y0) * w + x0) * 4], &src[(static_cast<size_t>(y0) * w + x1) * 4],
                                       &src[(static_cast<size_t>(y1) * w + x0) * 4], &src[(static_cast<size_t>(y1) * w + x1) * 4]};
                uint8_t* o = &dst[(static_cast<size_t>(y) * nw + x) * 4];
                for (int c = 0; c < 3; ++c) o[c] = encode((toLinear[p[0][c]] + toLinear[p[1][c]] + toLinear[p[2][c]] + toLinear[p[3][c]]) * 0.25f);
                o[3] = static_cast<uint8_t>((p[0][3] + p[1][3] + p[2][3] + p[3][3] + 2) / 4);
            }
        texture.mips.push_back(std::move(dst));
        w = nw;
        h = nh;
    }
}

}  // namespace me

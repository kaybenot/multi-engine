#include "WgslFixup.h"

#include <algorithm>
#include <cctype>
#include <map>

namespace me::webgpu {

namespace {

bool identChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

size_t skipSpaces(std::string_view s, size_t i) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return i;
}

// The index of the bracket that closes the one at `open` (( [ { <), or npos.
size_t matching(std::string_view s, size_t open) {
    const char o = s[open];
    const char c = o == '(' ? ')' : o == '[' ? ']' : o == '{' ? '}' : '>';
    int depth = 0;
    for (size_t i = open; i < s.size(); ++i) {
        if (s[i] == o) ++depth;
        else if (s[i] == c && --depth == 0) return i;
    }
    return std::string_view::npos;
}

// `token` at `i` as a whole word.
bool wordAt(std::string_view s, size_t i, std::string_view token) {
    if (s.compare(i, token.size(), token) != 0) return false;
    if (i > 0 && identChar(s[i - 1])) return false;
    const size_t end = i + token.size();
    return end >= s.size() || !identChar(s[end]);
}

WGPUTextureFormat storageFormat(std::string_view f) {
    static const std::map<std::string_view, WGPUTextureFormat> formats = {
        {"rgba8unorm", WGPUTextureFormat_RGBA8Unorm}, {"rgba8snorm", WGPUTextureFormat_RGBA8Snorm},
        {"rgba8uint", WGPUTextureFormat_RGBA8Uint},   {"rgba8sint", WGPUTextureFormat_RGBA8Sint},
        {"rgba16float", WGPUTextureFormat_RGBA16Float}, {"rgba16uint", WGPUTextureFormat_RGBA16Uint},
        {"rgba32float", WGPUTextureFormat_RGBA32Float}, {"rgba32uint", WGPUTextureFormat_RGBA32Uint},
        {"r32float", WGPUTextureFormat_R32Float},     {"r32uint", WGPUTextureFormat_R32Uint},
        {"r32sint", WGPUTextureFormat_R32Sint},       {"rg32float", WGPUTextureFormat_RG32Float},
        {"bgra8unorm", WGPUTextureFormat_BGRA8Unorm}, {"r16float", WGPUTextureFormat_R16Float},
        {"rg16float", WGPUTextureFormat_RG16Float},   {"r8unorm", WGPUTextureFormat_R8Unorm},
        {"rg8unorm", WGPUTextureFormat_RG8Unorm},     {"rgb10a2unorm", WGPUTextureFormat_RGB10A2Unorm},
        {"rg11b10ufloat", WGPUTextureFormat_RG11B10Ufloat},
    };
    auto it = formats.find(f);
    return it == formats.end() ? WGPUTextureFormat_Undefined : it->second;
}

WGPUTextureViewDimension dimensionOf(std::string_view d) {
    if (d == "1d") return WGPUTextureViewDimension_1D;
    if (d == "2d") return WGPUTextureViewDimension_2D;
    if (d == "2d_array") return WGPUTextureViewDimension_2DArray;
    if (d == "3d") return WGPUTextureViewDimension_3D;
    if (d == "cube") return WGPUTextureViewDimension_Cube;
    if (d == "cube_array") return WGPUTextureViewDimension_CubeArray;
    return WGPUTextureViewDimension_Undefined;
}

// Fills the kind (and texture details) of a declaration from its address space and type.
bool classify(std::string_view space, std::string_view type, WgslResource& r) {
    if (space.find("uniform") != std::string_view::npos) {
        r.kind = WgslResource::Kind::UniformBuffer;
        return true;
    }
    if (space.find("storage") != std::string_view::npos) {
        r.kind = space.find("read_write") != std::string_view::npos ? WgslResource::Kind::StorageBuffer : WgslResource::Kind::ReadOnlyStorageBuffer;
        return true;
    }
    if (type.rfind("sampler_comparison", 0) == 0) {
        r.kind = WgslResource::Kind::ComparisonSampler;
        return true;
    }
    if (type.rfind("sampler", 0) == 0) {
        r.kind = WgslResource::Kind::Sampler;
        return true;
    }
    const size_t lt = type.find('<');
    const std::string_view base = type.substr(0, lt);
    const std::string_view args = lt == std::string_view::npos ? std::string_view{} : type.substr(lt + 1, type.rfind('>') - lt - 1);
    if (base.rfind("texture_storage_", 0) == 0) {
        r.kind = WgslResource::Kind::StorageTexture;
        r.dimension = dimensionOf(base.substr(16));
        const size_t comma = args.find(',');
        std::string_view fmt = args.substr(0, comma), access = comma == std::string_view::npos ? std::string_view{} : args.substr(comma + 1);
        while (!fmt.empty() && fmt.back() == ' ') fmt.remove_suffix(1);
        while (!access.empty() && access.front() == ' ') access.remove_prefix(1);
        r.storageFormat = storageFormat(fmt);
        r.access = access == "read" ? WGPUStorageTextureAccess_ReadOnly
                   : access == "read_write" ? WGPUStorageTextureAccess_ReadWrite
                                            : WGPUStorageTextureAccess_WriteOnly;
        return r.storageFormat != WGPUTextureFormat_Undefined;
    }
    if (base.rfind("texture_depth_multisampled_2d", 0) == 0) {
        r.kind = WgslResource::Kind::DepthTexture;
        r.multisampled = true;
        r.sampleType = WGPUTextureSampleType_Depth;
        return true;
    }
    if (base.rfind("texture_depth_", 0) == 0) {
        r.kind = WgslResource::Kind::DepthTexture;
        r.dimension = dimensionOf(base.substr(14));
        r.sampleType = WGPUTextureSampleType_Depth;
        return true;
    }
    if (base.rfind("texture_", 0) == 0) {
        r.kind = WgslResource::Kind::Texture;
        if (base == "texture_multisampled_2d") {
            r.multisampled = true;
            r.dimension = WGPUTextureViewDimension_2D;
        } else {
            r.dimension = dimensionOf(base.substr(8));
        }
        r.sampleType = args == "u32" ? WGPUTextureSampleType_Uint : args == "i32" ? WGPUTextureSampleType_Sint : WGPUTextureSampleType_Float;
        return r.dimension != WGPUTextureViewDimension_Undefined;
    }
    return false;
}

struct Decl {
    size_t numberBegin = 0, numberEnd = 0;  // the digits of @binding(...)
    WgslResource resource;
};

// Negates the y of the clip position every @vertex function returns.
void flipVertexY(std::string& code) {
    // the position member of each struct: struct NAME { ... @builtin(position) MEMBER : vec4<f32>, ... }
    std::map<std::string, std::string> positionOf;
    for (size_t at = code.find("struct "); at != std::string::npos; at = code.find("struct ", at + 7)) {
        if (!wordAt(code, at, "struct")) continue;
        size_t i = skipSpaces(code, at + 6);
        size_t e = i;
        while (e < code.size() && identChar(code[e])) ++e;
        const std::string name = code.substr(i, e - i);
        const size_t open = code.find('{', e);
        if (open == std::string::npos) break;
        const size_t close = matching(code, open);
        if (close == std::string::npos) break;
        const size_t pos = code.find("@builtin(position)", open);
        if (pos != std::string::npos && pos < close) {
            size_t m = skipSpaces(code, pos + 18);
            size_t me = m;
            while (me < code.size() && identChar(code[me])) ++me;
            positionOf[name] = code.substr(m, me - m);
        }
    }
    // every @vertex function, from the last one (the text before stays where it is)
    std::vector<size_t> vertexAt;
    for (size_t at = code.find("@vertex"); at != std::string::npos; at = code.find("@vertex", at + 7)) vertexAt.push_back(at);
    for (auto it = vertexAt.rbegin(); it != vertexAt.rend(); ++it) {
        const size_t fn = code.find("fn ", *it);
        if (fn == std::string::npos) continue;
        const size_t paren = code.find('(', fn);
        const size_t paramsEnd = paren == std::string::npos ? paren : matching(code, paren);
        if (paramsEnd == std::string::npos) continue;
        const size_t open = code.find('{', paramsEnd);
        const size_t arrow = code.find("->", paramsEnd);
        if (open == std::string::npos || arrow == std::string::npos || arrow > open) continue;
        std::string ret = code.substr(arrow + 2, open - arrow - 2);
        const bool direct = ret.find("@builtin(position)") != std::string::npos;
        if (direct) ret = ret.substr(ret.find(')') + 1);
        while (!ret.empty() && std::isspace(static_cast<unsigned char>(ret.front()))) ret.erase(0, 1);
        while (!ret.empty() && std::isspace(static_cast<unsigned char>(ret.back()))) ret.pop_back();
        std::string field;
        if (!direct) {
            auto p = positionOf.find(ret);
            if (p == positionOf.end()) continue;
            field = "." + p->second;
        }
        const size_t close = matching(code, open);
        if (close == std::string::npos) continue;
        // the returns of this body, last first
        std::vector<size_t> returns;
        for (size_t r = code.find("return", open); r != std::string::npos && r < close; r = code.find("return", r + 6))
            if (wordAt(code, r, "return")) returns.push_back(r);
        for (auto rt = returns.rbegin(); rt != returns.rend(); ++rt) {
            const size_t exprBegin = *rt + 6;
            size_t i = exprBegin;
            int depth = 0;
            while (i < code.size() && !(code[i] == ';' && depth == 0)) {
                if (code[i] == '(' || code[i] == '[') ++depth;
                else if (code[i] == ')' || code[i] == ']') --depth;
                ++i;
            }
            const std::string expr = code.substr(exprBegin, i - exprBegin);
            const std::string replacement = "{ var _meOut : " + ret + " =" + expr + "; _meOut" + field + ".y = -_meOut" + field + ".y; return _meOut; }";
            code.replace(*rt, i + 1 - *rt, replacement);
        }
    }
}

// textureSample needs implicit derivatives: only fragment shaders have them. Elsewhere it samples mip 0.
void explicitLod(std::string& code) {
    const std::string_view call = "textureSample(";
    for (size_t at = code.find(call); at != std::string::npos; at = code.find(call, at + 1)) {
        if (at > 0 && identChar(code[at - 1])) continue;
        const size_t open = at + call.size() - 1;
        const size_t close = matching(code, open);
        if (close == std::string::npos) return;
        code.insert(close, ", 0.0f");
        code.replace(at, call.size(), "textureSampleLevel(");
    }
}

}  // namespace

bool fixupWgsl(std::string_view slang, WgslModule& out, std::string* error) {
    out = WgslModule{};
    std::string code(slang);
    // ---- push constants: var<immediate> -> a uniform block in group 0 (bound with a dynamic offset)
    for (size_t at = code.find("var<immediate>"); at != std::string::npos; at = code.find("var<immediate>", at + 1)) {
        size_t i = skipSpaces(code, at + 14);
        size_t e = i;
        while (e < code.size() && identChar(code[e])) ++e;
        WgslResource r;
        r.kind = WgslResource::Kind::Push;
        r.group = kPushGroup;
        r.binding = kPushBinding;
        r.name = code.substr(i, e - i);
        out.resources.push_back(r);
        code.replace(at, 14, "@group(" + std::to_string(kPushGroup) + ") @binding(" + std::to_string(kPushBinding) + ") var<uniform>");
    }
    for (size_t at = code.find("requires"); at != std::string::npos; at = code.find("requires", at + 1)) {
        if (!wordAt(code, at, "requires")) continue;
        const size_t semi = code.find(';', at);
        if (semi == std::string::npos) break;
        std::string list = code.substr(at + 8, semi - at - 8);
        // drop immediate_address_space from the list (the whole directive when it was the only one)
        const size_t f = list.find("immediate_address_space");
        if (f == std::string::npos) continue;
        list.erase(f, 23);
        std::string rest;
        for (char c : list)
            if (c != ' ' && c != '\t') rest += c;
        while (rest.find(",,") != std::string::npos) rest.erase(rest.find(",,"), 1);
        if (!rest.empty() && rest.front() == ',') rest.erase(0, 1);
        if (!rest.empty() && rest.back() == ',') rest.pop_back();
        code.replace(at, semi + 1 - at, rest.empty() ? std::string() : "requires " + rest + ";");
    }

    // ---- resource declarations: @binding(B) @group(G) var<space> NAME : TYPE;
    std::vector<Decl> decls;
    for (size_t at = code.find("@binding("); at != std::string::npos; at = code.find("@binding(", at + 1)) {
        Decl d;
        d.numberBegin = at + 9;
        d.numberEnd = code.find(')', d.numberBegin);
        if (d.numberEnd == std::string::npos) break;
        const uint32_t binding = static_cast<uint32_t>(std::stoul(code.substr(d.numberBegin, d.numberEnd - d.numberBegin)));
        size_t i = skipSpaces(code, d.numberEnd + 1);
        if (code.compare(i, 7, "@group(") != 0) continue;
        const size_t groupEnd = code.find(')', i);
        const uint32_t group = static_cast<uint32_t>(std::stoul(code.substr(i + 7, groupEnd - i - 7)));
        i = skipSpaces(code, groupEnd + 1);
        if (!wordAt(code, i, "var")) continue;
        i += 3;
        std::string_view space;
        if (code[i] == '<') {
            const size_t gt = code.find('>', i);
            space = std::string_view(code).substr(i + 1, gt - i - 1);
            i = gt + 1;
        }
        i = skipSpaces(code, i);
        size_t e = i;
        while (e < code.size() && identChar(code[e])) ++e;
        d.resource.name = code.substr(i, e - i);
        const size_t colon = code.find(':', e);
        const size_t semi = code.find(';', colon);
        std::string_view type = std::string_view(code).substr(colon + 1, semi - colon - 1);
        while (!type.empty() && type.front() == ' ') type.remove_prefix(1);
        while (!type.empty() && type.back() == ' ') type.remove_suffix(1);
        d.resource.group = group;
        d.resource.binding = binding;
        if (group == kPushGroup && binding == kPushBinding) continue;  // the push block (above)
        if (!classify(space, type, d.resource)) {
            if (error) *error = "unknown resource type '" + std::string(type) + "' of " + d.resource.name;
            return false;
        }
        decls.push_back(std::move(d));
    }
    // the sampler half of a combined texture + sampler: NAME_sampler_N next to NAME_texture_N
    std::map<std::string, size_t> byName;
    for (size_t i = 0; i < decls.size(); ++i) byName[decls[i].resource.name] = i;
    for (Decl& d : decls) {
        WgslResource& r = d.resource;
        r.rhiBinding = r.binding;
        const size_t s = r.name.rfind("_sampler_");
        if (s != std::string::npos) {
            auto tex = byName.find(r.name.substr(0, s) + "_texture_" + r.name.substr(s + 9));
            if (tex != byName.end() && decls[tex->second].resource.group == r.group) {
                r.combinedSampler = true;
                r.rhiBinding = decls[tex->second].resource.binding;
            }
        }
    }
    for (auto it = decls.rbegin(); it != decls.rend(); ++it) {
        WgslResource& r = it->resource;
        r.binding = r.combinedSampler ? r.rhiBinding * 2 + 1 : r.rhiBinding * 2;
        code.replace(it->numberBegin, it->numberEnd - it->numberBegin, std::to_string(r.binding));
    }
    for (Decl& d : decls) out.resources.push_back(std::move(d.resource));

    // ---- stages
    out.vertex = code.find("@vertex") != std::string::npos;
    out.fragment = code.find("@fragment") != std::string::npos;
    out.compute = code.find("@compute") != std::string::npos;
    if (out.vertex) flipVertexY(code);
    if (!out.fragment) explicitLod(code);

    // ---- @interpolate outside stage inputs / outputs (members without @location)
    std::string fixed;
    fixed.reserve(code.size() + 64);
    fixed += "diagnostic(off, derivative_uniformity);\n";
    size_t lineStart = 0;
    while (lineStart < code.size()) {
        size_t lineEnd = code.find('\n', lineStart);
        if (lineEnd == std::string::npos) lineEnd = code.size();
        std::string line = code.substr(lineStart, lineEnd - lineStart);
        const size_t interp = line.find("@interpolate(");
        if (interp != std::string::npos && line.find("@location(") == std::string::npos) {
            const size_t close = line.find(')', interp);
            size_t after = close == std::string::npos ? line.size() : close + 1;
            while (after < line.size() && line[after] == ' ') ++after;
            line.erase(interp, after - interp);
        }
        fixed += line;
        fixed += '\n';
        lineStart = lineEnd + 1;
    }
    out.code = std::move(fixed);
    return true;
}

}  // namespace me::webgpu

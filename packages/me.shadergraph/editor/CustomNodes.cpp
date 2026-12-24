#include "CustomNodes.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "Subgraph.h"

namespace me::shadergraph {
namespace fs = std::filesystem;

namespace {

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// Splits at top-level commas (not inside parentheses).
std::vector<std::string> splitTopLevel(const std::string& s) {
    std::vector<std::string> parts;
    int depth = 0;
    std::string cur;
    for (char c : s) {
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (c == ',' && depth == 0) {
            parts.push_back(trim(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!trim(cur).empty()) parts.push_back(trim(cur));
    return parts;
}

std::array<float, 4> parseDefault(const std::string& text) {
    std::array<float, 4> v{0, 0, 0, 0};
    std::string s = trim(text);
    if (s == "true") return {1, 0, 0, 0};
    if (s == "false") return v;
    const size_t open = s.find('(');
    if (open != std::string::npos) s = s.substr(open + 1, s.rfind(')') - open - 1);
    const std::vector<std::string> parts = splitTopLevel(s);
    for (size_t i = 0; i < parts.size() && i < 4; ++i) v[i] = std::strtof(parts[i].c_str(), nullptr);
    if (parts.size() == 1)
        for (size_t i = 1; i < 4; ++i) v[i] = v[0];  // float3(1) style splat
    return v;
}

}  // namespace

PortType parseType(const std::string& t, bool* ok) {
    if (ok) *ok = true;
    if (t == "float" || t == "half" || t == "float1" || t == "int" || t == "uint") return PortType::Float;
    if (t == "float2" || t == "half2") return PortType::Vec2;
    if (t == "float3" || t == "half3") return PortType::Vec3;
    if (t == "float4" || t == "half4") return PortType::Vec4;
    if (t == "bool") return PortType::Bool;
    if (t == "float2x2") return PortType::Mat2;
    if (t == "float3x3") return PortType::Mat3;
    if (t == "float4x4") return PortType::Mat4;
    if (t == "Sampler2D" || t == "Texture2D") return PortType::Texture2D;
    if (ok) *ok = false;
    return PortType::Float;
}

std::vector<CustomParam> parseParameters(const std::string& text) {
    // Defaults may also be written as comments ("float Amount /*= 0.5*/"): Slang only allows
    // real defaults on the last parameters.
    std::string list = text;
    for (size_t at; (at = list.find("/*=")) != std::string::npos;) {
        const size_t end = list.find("*/", at);
        list = list.substr(0, at) + "=" + list.substr(at + 3, end == std::string::npos ? std::string::npos : end - at - 3) +
               (end == std::string::npos ? "" : list.substr(end + 2));
    }
    std::vector<CustomParam> params;
    for (const std::string& part : splitTopLevel(list)) {
        if (part.empty()) continue;
        CustomParam p;
        std::string decl = part;
        const size_t eq = decl.find('=');
        if (eq != std::string::npos) {
            p.value = parseDefault(decl.substr(eq + 1));
            decl = trim(decl.substr(0, eq));
        }
        std::istringstream in(decl);
        std::vector<std::string> words;
        for (std::string w; in >> w;) words.push_back(w);
        if (!words.empty() && (words[0] == "out" || words[0] == "inout")) {
            p.output = true;
            words.erase(words.begin());
        } else if (!words.empty() && words[0] == "in") {
            words.erase(words.begin());
        }
        if (words.size() != 2) {
            p.error = "cannot read the parameter '" + part + "' (expected: type name)";
            params.push_back(p);
            continue;
        }
        bool known = false;
        p.type = parseType(words[0], &known);
        p.name = words[1];
        if (!known) p.error = "unknown type '" + words[0] + "' (use float, float2, float3, float4, bool, float3x3, float4x4 or Sampler2D)";
        params.push_back(p);
    }
    return params;
}

std::vector<NodeDef> parseNodeLibrary(const std::string& text, const std::string& path, const std::string& idPrefix,
                                      std::vector<std::string>* problems) {
    std::vector<NodeDef> defs;
    size_t at = 0;
    while ((at = text.find("@node", at)) != std::string::npos) {
        const size_t lineEnd = text.find('\n', at);
        // a marker starts its comment line; anywhere else it is prose about markers
        const size_t lineStart = at == 0 ? 0 : text.rfind('\n', at - 1) + 1;
        if (text.find_first_not_of(" \t/*", lineStart) != at) {
            at += 5;
            continue;
        }
        std::string header = trim(text.substr(at + 5, lineEnd == std::string::npos ? std::string::npos : lineEnd - at - 5));
        at = lineEnd == std::string::npos ? text.size() : lineEnd + 1;
        std::string description;
        if (const size_t colon = header.find(':'); colon != std::string::npos) {
            description = trim(header.substr(colon + 1));
            header = trim(header.substr(0, colon));
        }
        // the signature: up to the first '{' or ';' after the marker
        const size_t brace = text.find_first_of("{;", at);
        if (brace == std::string::npos) break;
        std::string signature = text.substr(at, brace - at);
        // drop comment lines between the marker and the function
        std::string cleaned;
        std::istringstream lines(signature);
        for (std::string l; std::getline(lines, l);) {
            const std::string t = trim(l);
            if (t.rfind("//", 0) == 0 || t.empty() || t[0] == '[') continue;
            cleaned += t + " ";
        }
        const size_t open = cleaned.find('('), close = cleaned.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close < open) {
            if (problems) problems->push_back(path + ": no function after \"@node " + header + "\"");
            continue;
        }
        std::istringstream head(cleaned.substr(0, open));
        std::vector<std::string> words;
        for (std::string w; head >> w;) words.push_back(w);
        if (words.size() < 2) {
            if (problems) problems->push_back(path + ": cannot read the function after \"@node " + header + "\"");
            continue;
        }
        const std::string returnType = words[words.size() - 2];
        const std::string fn = words.back();
        bool returnKnown = true;
        const PortType returnPort = returnType == "void" ? PortType::Float : parseType(returnType, &returnKnown);
        const std::vector<CustomParam> params = parseParameters(cleaned.substr(open + 1, close - open - 1));

        NodeDef d;
        const size_t slash = header.rfind('/');
        d.name = trim(slash == std::string::npos ? header : header.substr(slash + 1));
        if (d.name.empty()) d.name = fn;
        d.category = "Custom" + (slash == std::string::npos ? std::string() : "/" + trim(header.substr(0, slash)));
        d.id = idPrefix + fn;
        d.description = description.empty() ? "From " + path : description;
        bool broken = !returnKnown;
        std::vector<int> inputIndex, outputIndex;
        for (const CustomParam& p : params) {
            if (!p.error.empty()) {
                broken = true;
                if (problems) problems->push_back(path + " (" + fn + "): " + p.error);
            }
            (p.output ? d.outputs : d.inputs).push_back(p.output ? out(p.name, p.type) : in(p.name, p.type, p.value));
        }
        const bool returns = returnType != "void";
        if (returns) d.outputs.insert(d.outputs.begin(), out("Out", returnPort));
        if (broken) continue;
        d.emit = [path, fn, params, returns](EmitContext& c) {
            c.global("include:" + path, "#include \"" + path + "\"\n");
            std::string call = fn + "(";
            int inputs = 0, outputs = returns ? 1 : 0;
            bool first = true;
            for (const CustomParam& p : params) {
                std::string arg = p.output ? c.output(outputs++) : p.type == PortType::Texture2D ? c.texture(inputs++) : c.input(inputs++);
                call += (first ? "" : ", ") + arg;
                first = false;
            }
            call += ")";
            c.line((returns ? c.output(0) + " = " : std::string()) + call + ";");
        };
        d.keywords = {fn, "custom"};
        defs.push_back(std::move(d));
    }
    return defs;
}

std::vector<NodeDef> scanNodeLibraries(const AssetDatabase& assets, std::vector<std::string>* problems) {
    std::vector<NodeDef> defs;
    for (const AssetInfo* info : assets.all()) {
        if (info->path.extension() != ".slang") continue;
        std::ifstream in(info->path);
        if (!in) continue;
        std::stringstream text;
        text << in.rdbuf();
        const std::string s = text.str();
        if (s.find("@node") == std::string::npos) continue;
        auto more = parseNodeLibrary(s, info->path.generic_string(), "custom." + AssetDatabase::idToString(info->id) + ".", problems);
        for (NodeDef& d : more) defs.push_back(std::move(d));
    }
    for (NodeDef& d : scanSubgraphs(assets, problems)) defs.push_back(std::move(d));
    return defs;
}

}  // namespace me::shadergraph

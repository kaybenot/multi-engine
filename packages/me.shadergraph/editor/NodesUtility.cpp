// Utility nodes: logic, channels (split / combine / swizzle / flip), lighting helpers, preview and
// the Custom Function node.
#include <cctype>
#include <cstring>
#include <functional>
#include <sstream>

#include <algorithm>
#include <array>

#include "CodeGen.h"
#include "CustomNodes.h"
#include "NodeLibrary.h"

namespace me::shadergraph {

namespace {
const PortType F = PortType::Float, V2 = PortType::Vec2, V3 = PortType::Vec3, V4 = PortType::Vec4, B = PortType::Bool, D = PortType::Dynamic;

NodeDef node(const std::string& id, const std::string& name, const std::string& category, const std::string& description) {
    NodeDef d;
    d.id = id;
    d.name = name;
    d.category = category;
    d.description = description;
    return d;
}
OptionDef text(const std::string& name, const std::string& value, bool multiline = false) {
    OptionDef o;
    o.name = name;
    o.defaultText = value;
    o.multiline = multiline;
    return o;
}
std::string optionText(const Node& n, const std::string& name, const std::string& fallback) {
    auto it = n.texts.find(name);
    return it != n.texts.end() ? it->second : fallback;
}
std::string identifier(const std::string& s) {
    std::string r;
    for (char c : s) r += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    if (r.empty() || std::isdigit(static_cast<unsigned char>(r[0]))) r = "f" + r;
    return r;
}
}  // namespace

void registerUtilityNodes(NodeLibrary& lib) {
    // ------------------------------------------------------------------ Utility/Logic
    const std::string logic = "Utility/Logic";
    auto simple = [&](const std::string& id, const std::string& name, const std::string& category, const std::string& description,
                      std::vector<PortDef> ins, std::vector<PortDef> outs, const std::string& code, std::vector<std::string> keywords = {}) {
        NodeDef d = node(id, name, category, description);
        d.inputs = std::move(ins);
        d.outputs = std::move(outs);
        d.code = code;
        d.keywords = std::move(keywords);
        lib.add(std::move(d));
    };
    simple("logic.all", "All", logic, "True if every component is not zero.", {in("In", D)}, {out("Out", B)}, "$o0 = all($i0 != 0.0);");
    simple("logic.any", "Any", logic, "True if any component is not zero.", {in("In", D)}, {out("Out", B)}, "$o0 = any($i0 != 0.0);");
    simple("logic.and", "And", logic, "A and B.", {in("A", B), in("B", B)}, {out("Out", B)}, "$o0 = $i0 && $i1;");
    simple("logic.or", "Or", logic, "A or B.", {in("A", B), in("B", B)}, {out("Out", B)}, "$o0 = $i0 || $i1;");
    simple("logic.not", "Not", logic, "Not In.", {in("In", B)}, {out("Out", B)}, "$o0 = !$i0;");
    simple("logic.nand", "Nand", logic, "Not (A and B).", {in("A", B), in("B", B)}, {out("Out", B)}, "$o0 = !($i0 && $i1);");
    simple("logic.branch", "Branch", logic, "True or False depending on Predicate.", {in("Predicate", B, {1, 0, 0, 0}), in("True", D, {1, 1, 1, 1}), in("False", D)},
           {out("Out", D)}, "$o0 = $i0 ? $i1 : $i2;", {"if", "select", "condition"});
    {
        NodeDef d = node("logic.compare", "Comparison", logic, "Compares A and B.");
        d.inputs = {in("A", F), in("B", F)};
        d.outputs = {out("Out", B)};
        d.options = {choice("Operation", {"Equal", "NotEqual", "Less", "LessOrEqual", "Greater", "GreaterOrEqual"})};
        d.emit = [](EmitContext& c) {
            static const char* ops[] = {"==", "!=", "<", "<=", ">", ">="};
            c.line(c.output(0) + " = " + c.input(0) + " " + ops[std::clamp(c.choice("Operation"), 0, 5)] + " " + c.input(1) + ";");
        };
        d.keywords = {"equal", "greater", "less", "if"};
        lib.add(d);
    }
    simple("logic.isinfinite", "Is Infinite", logic, "True for infinity.", {in("In", F)}, {out("Out", B)}, "$o0 = isinf($i0);");
    simple("logic.isnan", "Is NaN", logic, "True for 'not a number'.", {in("In", F)}, {out("Out", B)}, "$o0 = isnan($i0);");

    // ------------------------------------------------------------------ Channel
    const std::string channel = "Channel";
    {
        NodeDef d = node("channel.split", "Split", channel, "The components of a vector.");
        d.inputs = {in("In", D)};
        d.outputs = {out("R", F), out("G", F), out("B", F), out("A", F)};
        d.emit = [](EmitContext& c) {
            const int n = components(c.inputType(0));
            const char* comps = "xyzw";
            for (int i = 0; i < 4; ++i)
                c.line(c.output(i) + " = " + (i < n ? (n == 1 ? c.input(0) : c.input(0) + "." + comps[i]) : std::string("0.0")) + ";");
        };
        d.keywords = {"components", "separate", "xyzw", "rgba"};
        lib.add(d);
    }
    simple("channel.combine", "Combine", channel, "A vector from its components.", {in("R", F), in("G", F), in("B", F), in("A", F)},
           {out("RGBA", V4), out("RGB", V3), out("RG", V2)}, "$o0 = float4($i0, $i1, $i2, $i3);\n$o1 = $o0.xyz;\n$o2 = $o0.xy;",
           {"append", "merge", "vector"});
    {
        NodeDef d = node("channel.swizzle", "Swizzle", channel, "Reorders components with a mask like \"zyx\" or \"rgba\" (1 to 4 letters).");
        d.inputs = {in("In", V4)};
        d.options = {text("Mask", "xyzw")};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            ins = {in("In", V4)};
            const std::string mask = optionText(n, "Mask", "xyzw");
            outs = {out("Out", vectorOf(static_cast<int>(std::clamp<size_t>(mask.size(), 1, 4))))};
        };
        d.emit = [](EmitContext& c) {
            std::string mask = c.text("Mask");
            std::string m;
            for (char ch : mask) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                const char* map = std::strchr("xyzwrgba", ch);
                if (!map || ch == 0) {
                    c.error("the mask may only use x y z w (or r g b a)");
                    return;
                }
                m += "xyzw"[(map - "xyzwrgba") % 4];
            }
            if (m.empty() || m.size() > 4) {
                c.error("the mask needs 1 to 4 letters");
                return;
            }
            c.line(c.output(0) + " = " + c.input(0) + "." + m + ";");
        };
        lib.add(d);
    }
    {
        NodeDef d = node("channel.flip", "Flip", channel, "Negates the chosen components.");
        d.inputs = {in("In", D)};
        d.outputs = {out("Out", D)};
        d.options = {choice("Red", {"Off", "On"}, 1), choice("Green", {"Off", "On"}), choice("Blue", {"Off", "On"}), choice("Alpha", {"Off", "On"})};
        d.emit = [](EmitContext& c) {
            const int n = components(c.outputType(0));
            const char* names[] = {"Red", "Green", "Blue", "Alpha"};
            std::string mask;
            for (int i = 0; i < n; ++i) mask += std::string(i ? ", " : "") + (c.choice(names[i]) ? "-1.0" : "1.0");
            c.line(c.output(0) + " = " + c.input(0) + " * (" + std::string(typeName(c.outputType(0))) + ")(" + mask + ");");
        };
        lib.add(d);
    }

    // ------------------------------------------------------------------ Utility/Lighting (custom lighting in Unlit graphs)
    const std::string lighting = "Utility/Lighting";
    {
        NodeDef d = node("light.lit", "Lit Shading", lighting,
                         "The engine's lit shading (sun + ambient, PBR) as a value: post-process it in an Unlit graph (toon steps, "
                         "rim light, ...).");
        PortDef emission = in("Emission", V3);
        emission.color = true;
        d.inputs = {inBound("Base Color", V3, Binding::TintedColor), inBound("Normal (World)", V3, Binding::NormalWS), in("Metallic", F),
                    in("Smoothness", F, {0.5f, 0, 0, 0}), emission, in("Ambient Occlusion", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", V3)};
        d.emit = [](EmitContext& c) {
            const std::string s = "s_" + c.unique();
            c.line("{ MESurface " + s + ";");
            c.line("  " + s + ".baseColor = " + c.input(0) + ";\n  " + s + ".normalWS = normalize(" + c.input(1) + ");\n  " + s +
                   ".metallic = " + c.input(2) + ";\n  " + s + ".smoothness = " + c.input(3) + ";\n  " + s + ".emission = " + c.input(4) +
                   ";\n  " + s + ".occlusion = " + c.input(5) + ";\n  " + s + ".alpha = 1.0;\n  " + s + ".light = meBaseLightOf(IN);");
            c.line("#if ME_SURFACE_TYPE\n  " + s + ".type = mePlainSurfaceType(IN.normalWS);\n#endif");
            c.line("  " + c.output(0) + " = meShadeLit(" + s + ", IN.positionWS, IN.viewDirWS); }");
        };
        d.keywords = {"pbr", "lighting", "custom lighting"};
        lib.add(d);
    }
    {
        NodeDef d = node("light.diffuse", "Main Light Diffuse", lighting, "Lambert lighting from the sun: N.L, half-Lambert and the lit color.");
        d.inputs = {inBound("Normal (World)", V3, Binding::NormalWS)};
        d.outputs = {out("Color", V3), out("NdotL", F), out("Half Lambert", F)};
        d.code =
            "$o1 = dot(normalize($i0), meMainLightDirection());\n$o2 = $o1 * 0.5 + 0.5;\n$o0 = meMainLightColor() * saturate($o1);";
        d.keywords = {"lambert", "ndotl", "toon"};
        lib.add(d);
    }
    {
        NodeDef d = node("light.specular", "Main Light Specular", lighting, "Blinn-Phong highlight of the sun.");
        d.inputs = {inBound("Normal (World)", V3, Binding::NormalWS), inBound("View Dir", V3, Binding::ViewDirWS), in("Smoothness", F, {0.5f, 0, 0, 0})};
        d.outputs = {out("Color", V3), out("Specular", F)};
        d.code =
            "$o1 = pow(saturate(dot(normalize($i0), normalize(meMainLightDirection() + normalize($i1)))), exp2(10.0 * $i2 + 1.0));\n"
            "$o0 = meMainLightColor() * $o1;";
        d.keywords = {"blinn", "phong", "highlight"};
        lib.add(d);
    }
    {
        NodeDef d = node("light.additional", "Additional Lights", lighting,
                         "Point, spot and area lights (and extra directional lights) reaching this point - the lights of its cluster. "
                         "Diffuse: sum of color x attenuation x N.L. Radiance: the same without N.L (for your own ramps).");
        d.inputs = {inBound("Position (World)", V3, Binding::PositionWS), inBound("Normal (World)", V3, Binding::NormalWS)};
        d.outputs = {out("Diffuse", V3), out("Radiance", V3)};
        d.code = "meAdditionalLightsDiffuse($i0, $i1, $o0, $o1);";
        d.keywords = {"point light", "spot light", "area light", "lights", "toon", "clustered"};
        lib.add(d);
    }

    // ------------------------------------------------------------------ Utility
    simple("util.preview", "Preview", "Utility", "Passes its input through: use it to preview the graph at this point.", {in("In", D)}, {out("Out", D)},
           "$o0 = $i0;", {"reroute", "redirect"});
    {
        NodeDef d = node("util.custom", "Custom Function", "Utility",
                         "Your own Slang code. Inline: write the body (assign every output). File: call a function from a .slang file "
                         "in Assets. Types: float, float2, float3, float4, bool, float3x3, float4x4, Sampler2D.");
        d.options = {choice("Mode", {"Inline", "File"}),    text("Name", "MyFunction"),     text("Inputs", "float3 In"),
                     text("Outputs", "float3 Out"),         text("Body", "Out = In;", true), text("File", "")};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            ins.clear();
            outs.clear();
            for (const CustomParam& p : parseParameters(optionText(n, "Inputs", "float3 In"))) ins.push_back(in(p.name, p.type, p.value));
            for (const CustomParam& p : parseParameters(optionText(n, "Outputs", "float3 Out"))) outs.push_back(out(p.name, p.type));
        };
        d.emit = [](EmitContext& c) {
            const std::string name = identifier(c.text("Name"));
            const auto inputs = parseParameters(c.text("Inputs"));
            const auto outputs = parseParameters(c.text("Outputs"));
            for (const auto* list : {&inputs, &outputs})
                for (const CustomParam& p : *list)
                    if (!p.error.empty()) c.error(p.error);
            if (outputs.empty()) c.error("a custom function needs at least one output");
            std::string fn = name;
            if (c.choice("Mode") == 0) {
                // inline: one function per distinct code (several nodes may share it)
                std::string signature;
                for (const CustomParam& p : inputs) signature += (signature.empty() ? "" : ", ") + std::string(typeName(p.type)) + " " + p.name;
                for (const CustomParam& p : outputs)
                    signature += (signature.empty() ? "" : ", ") + std::string("out ") + typeName(p.type) + " " + p.name;
                const std::string body = c.text("Body");
                const size_t hash = std::hash<std::string>{}(signature + "\n" + body);
                fn = "cf_" + name + "_" + std::to_string(hash % 1000000007u);
                c.global(fn, "void " + fn + "(" + signature + ")\n{\n" + body + "\n}\n");
            } else {
                const std::string file = c.text("File");
                uint64_t asset = 0;
                for (char ch : file) {
                    const int digit = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
                    if (digit < 0) break;
                    asset = (asset << 4) | static_cast<uint64_t>(digit);
                }
                const std::string path = c.assetPath(asset);
                if (path.empty()) {
                    c.error("pick the .slang file of this custom function");
                    return;
                }
                c.global("include:" + path, "#include \"" + path + "\"\n");
            }
            std::string call = fn + "(";
            bool first = true;
            for (size_t i = 0; i < inputs.size(); ++i) {
                call += (first ? "" : ", ") + (inputs[i].type == PortType::Texture2D ? c.texture(static_cast<int>(i)) : c.input(static_cast<int>(i)));
                first = false;
            }
            for (size_t i = 0; i < outputs.size(); ++i) {
                call += (first ? "" : ", ") + c.output(static_cast<int>(i));
                first = false;
            }
            c.line(call + ");");
        };
        d.keywords = {"code", "hlsl", "slang", "custom"};
        lib.add(d);
    }
}

}  // namespace me::shadergraph

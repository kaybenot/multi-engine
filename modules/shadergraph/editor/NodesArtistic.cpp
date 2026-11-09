// Artistic nodes: color adjustments, blend modes, masks, normals, color spaces.
#include <algorithm>
#include <array>

#include "CodeGen.h"
#include "NodeLibrary.h"

namespace me::shadergraph {

namespace {
const PortType F = PortType::Float, V2 = PortType::Vec2, V3 = PortType::Vec3, V4 = PortType::Vec4, D = PortType::Dynamic;

NodeDef node(const std::string& id, const std::string& name, const std::string& category, const std::string& description) {
    NodeDef d;
    d.id = id;
    d.name = name;
    d.category = category;
    d.description = description;
    return d;
}
PortDef color3(const std::string& name, std::array<float, 4> v) {
    PortDef p = in(name, V3, v);
    p.color = true;
    return p;
}
}  // namespace

void registerArtisticNodes(NodeLibrary& lib) {
    // ------------------------------------------------------------------ Artistic/Adjustment
    const std::string adj = "Artistic/Adjustment";
    {
        NodeDef d = node("art.channelmixer", "Channel Mixer", adj, "Each output channel as a mix of the input channels.");
        d.inputs = {in("In", V3), in("Red Out", V3, {1, 0, 0, 0}), in("Green Out", V3, {0, 1, 0, 0}), in("Blue Out", V3, {0, 0, 1, 0})};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meChannelMixer($i0, $i1, $i2, $i3);";
        lib.add(d);
    }
    {
        NodeDef d = node("art.contrast", "Contrast", adj, "Pushes colors away from (or towards) middle gray.");
        d.inputs = {in("In", V3), in("Contrast", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meContrast($i0, $i1);";
        lib.add(d);
    }
    {
        NodeDef d = node("art.hue", "Hue", adj, "Rotates the hue of a color.");
        d.inputs = {in("In", V3), in("Offset", F)};
        d.outputs = {out("Out", V3)};
        d.options = {choice("Range", {"Degrees", "Normalized"})};
        d.emit = [](EmitContext& c) {
            c.line(c.output(0) + " = meHue(" + c.input(0) + ", " + c.input(1) + ", " + (c.choice("Range") == 0 ? "1" : "0") + ");");
        };
        lib.add(d);
    }
    {
        NodeDef d = node("art.invert", "Invert Colors", adj, "1 - value for the chosen channels.");
        d.inputs = {in("In", D)};
        d.outputs = {out("Out", D)};
        d.options = {choice("Red", {"Off", "On"}, 1), choice("Green", {"Off", "On"}, 1), choice("Blue", {"Off", "On"}, 1), choice("Alpha", {"Off", "On"})};
        d.emit = [](EmitContext& c) {
            const int n = components(c.outputType(0));
            const char* names[] = {"Red", "Green", "Blue", "Alpha"};
            std::string mask;
            for (int i = 0; i < n; ++i) mask += std::string(i ? ", " : "") + (c.choice(names[i]) ? "1.0" : "0.0");
            const std::string t = typeName(c.outputType(0));
            c.line(c.output(0) + " = abs((" + t + ")(" + mask + ") - " + c.input(0) + ");");
        };
        d.keywords = {"negative"};
        lib.add(d);
    }
    {
        NodeDef d = node("art.replacecolor", "Replace Color", adj, "Replaces colors close to From with To.");
        d.inputs = {in("In", V3), color3("From", {0, 0, 0, 0}), color3("To", {0, 0, 0, 0}), in("Range", F), in("Fuzziness", F)};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meReplaceColor($i0, $i1, $i2, $i3, $i4);";
        lib.add(d);
    }
    {
        NodeDef d = node("art.saturation", "Saturation", adj, "0 = gray, 1 = unchanged, above 1 = more colorful.");
        d.inputs = {in("In", V3), in("Saturation", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meSaturation($i0, $i1);";
        d.keywords = {"desaturate", "grayscale"};
        lib.add(d);
    }
    {
        NodeDef d = node("art.whitebalance", "White Balance", adj, "Warmer / colder (Temperature) and green / magenta (Tint).");
        d.inputs = {in("In", V3), in("Temperature", F), in("Tint", F)};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meWhiteBalance($i0, $i1, $i2);";
        lib.add(d);
    }

    // ------------------------------------------------------------------ Artistic/Blend
    {
        NodeDef d = node("art.blend", "Blend", "Artistic/Blend", "Blends Blend over Base with a blend mode, like layers in an image editor.");
        d.inputs = {in("Base", D), in("Blend", D), in("Opacity", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", D)};
        static const std::vector<std::string> modes = {"Burn",         "Darken",     "Difference",  "Dodge",       "Divide",       "Exclusion",
                                                       "HardLight",    "HardMix",    "Lighten",     "LinearBurn",  "LinearDodge",  "LinearLight",
                                                       "LinearLightAddSub", "Multiply", "Negation", "Overlay",     "PinLight",     "Screen",
                                                       "SoftLight",    "Subtract",   "VividLight",  "Overwrite"};
        d.options = {choice("Mode", modes, 15)};
        d.emit = [](EmitContext& c) {
            const int m = std::clamp(c.choice("Mode"), 0, static_cast<int>(modes.size()) - 1);
            c.line(c.output(0) + " = lerp(" + c.input(0) + ", meBlend" + modes[static_cast<size_t>(m)] + "(" + c.input(0) + ", " + c.input(1) + "), " +
                   c.input(2) + ");");
        };
        d.keywords = {"overlay", "screen", "multiply", "layer"};
        lib.add(d);
    }

    // ------------------------------------------------------------------ Artistic/Filter
    {
        NodeDef d = node("art.dither", "Dither", "Artistic/Filter", "Ordered (Bayer) dithering: compare with Alpha Clip for screen-door transparency.");
        d.inputs = {in("In", D), inBound("Screen Position", V4, Binding::ScreenPos)};
        d.outputs = {out("Out", D)};
        d.emit = [](EmitContext& c) {
            const PortType t = c.outputType(0);
            const std::string pixel = "(" + c.input(1) + ").xy * meFrame.screen.xy";
            c.line(c.output(0) + " = " + convert("meDither(" + convert(c.input(0), t, V4) + ", " + pixel + ")", V4, t) + ";");
        };
        lib.add(d);
    }

    // ------------------------------------------------------------------ Artistic/Mask
    {
        NodeDef d = node("art.channelmask", "Channel Mask", "Artistic/Mask", "Keeps the chosen channels, the others become 0.");
        d.inputs = {in("In", D)};
        d.outputs = {out("Out", D)};
        d.options = {choice("Red", {"Off", "On"}, 1), choice("Green", {"Off", "On"}), choice("Blue", {"Off", "On"}), choice("Alpha", {"Off", "On"})};
        d.emit = [](EmitContext& c) {
            const int n = components(c.outputType(0));
            const char* names[] = {"Red", "Green", "Blue", "Alpha"};
            std::string mask;
            for (int i = 0; i < n; ++i) mask += std::string(i ? ", " : "") + (c.choice(names[i]) ? "1.0" : "0.0");
            c.line(c.output(0) + " = " + c.input(0) + " * (" + std::string(typeName(c.outputType(0))) + ")(" + mask + ");");
        };
        lib.add(d);
    }
    {
        NodeDef d = node("art.colormask", "Color Mask", "Artistic/Mask", "1 where the input is close to Mask Color.");
        d.inputs = {in("In", V3), color3("Mask Color", {0, 0, 0, 0}), in("Range", F), in("Fuzziness", F)};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = meColorMask($i0, $i1, $i2, $i3);";
        lib.add(d);
    }

    // ------------------------------------------------------------------ Artistic/Normal
    const std::string normal = "Artistic/Normal";
    {
        NodeDef d = node("art.normalblend", "Normal Blend", normal, "Combines two tangent-space normals (detail normal maps).");
        d.inputs = {in("A", V3, {0, 0, 1, 0}), in("B", V3, {0, 0, 1, 0})};
        d.outputs = {out("Out", V3)};
        d.options = {choice("Mode", {"Default", "Reoriented"})};
        d.emit = [](EmitContext& c) {
            c.line(c.output(0) + " = " + (c.choice("Mode") == 1 ? "meNormalBlendReoriented(" : "meNormalBlend(") + c.input(0) + ", " + c.input(1) + ");");
        };
        lib.add(d);
    }
    {
        NodeDef d = node("art.normalfromheight", "Normal From Height", normal, "A normal from a height value (bumps without a normal map).");
        d.inputs = {in("In", F), in("Strength", F, {0.01f, 0, 0, 0})};
        d.outputs = {out("Out", V3)};
        d.options = {choice("Output Space", {"Tangent", "World"})};
        d.code = "$o0 = meNormalFromHeight($IN, $i0, $i1, $cOutputSpace);";
        d.stage = StageRule::FragmentOnly;
        d.keywords = {"bump", "height map"};
        lib.add(d);
    }
    {
        NodeDef d = node("art.normalstrength", "Normal Strength", normal, "Makes a normal map stronger or weaker.");
        d.inputs = {in("In", V3, {0, 0, 1, 0}), in("Strength", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meNormalStrength($i0, $i1);";
        lib.add(d);
    }
    {
        NodeDef d = node("art.normalunpack", "Normal Unpack", normal, "A normal map texel (0..1) -> a tangent-space normal.");
        d.inputs = {in("In", V4, {0.5f, 0.5f, 1, 1})};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meNormalUnpack($i0);";
        lib.add(d);
    }
    {
        NodeDef d = node("art.normalreconstructz", "Normal Reconstruct Z", normal, "Rebuilds Z of a normal from X and Y (two-channel normal maps).");
        d.inputs = {in("In", V2)};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meNormalReconstructZ($i0);";
        lib.add(d);
    }
    {
        NodeDef d = node("art.normalfromtexture", "Normal From Texture", normal, "A normal from a height texture by sampling its neighbors.");
        d.inputs = {in("Texture", PortType::Texture2D), inBound("UV", V2, Binding::UV0), in("Offset", F, {0.5f, 0, 0, 0}), in("Strength", F, {8, 0, 0, 0})};
        d.outputs = {out("Out", V3)};
        d.options = {choice("Default", {"White", "Black", "Gray", "Normal"}), choice("Filter", {"Point", "Linear", "Trilinear"}, 2),
                     choice("Wrap", {"Repeat", "Clamp", "Mirror"})};
        d.emit = [](EmitContext& c) {
            const std::string t = c.texture(0), uv = c.input(1), n = c.unique();
            const std::string sample = c.vertexStage() ? ".SampleLevel(" : ".Sample(";
            const std::string lod = c.vertexStage() ? ", 0)" : ")";
            c.line("{ float o_" + n + " = pow(" + c.input(2) + ", 3.0) * 0.1;");
            c.line("  float2 off_" + n + " = float2(o_" + n + ", 0);");
            c.line("  float h_" + n + " = " + t + sample + uv + lod + ".r;");
            c.line("  float hx_" + n + " = " + t + sample + uv + " + off_" + n + ".xy" + lod + ".r;");
            c.line("  float hy_" + n + " = " + t + sample + uv + " + off_" + n + ".yx" + lod + ".r;");
            c.line("  " + c.output(0) + " = normalize(float3((h_" + n + " - hx_" + n + ") * " + c.input(3) + ", (h_" + n + " - hy_" + n + ") * " +
                   c.input(3) + ", 1.0)); }");
        };
        lib.add(d);
    }

    // ------------------------------------------------------------------ Artistic/Utility
    {
        NodeDef d = node("art.colorspace", "Colorspace Conversion", "Artistic/Utility", "Converts a color between sRGB, linear and HSV.");
        d.inputs = {in("In", V3)};
        d.outputs = {out("Out", V3)};
        d.options = {choice("From", {"RGB", "Linear", "HSV"}), choice("To", {"RGB", "Linear", "HSV"}, 1)};
        d.code = "$o0 = meColorspace($i0, $cFrom, $cTo);";
        d.keywords = {"hsv", "srgb", "gamma"};
        lib.add(d);
    }
}

}  // namespace me::shadergraph

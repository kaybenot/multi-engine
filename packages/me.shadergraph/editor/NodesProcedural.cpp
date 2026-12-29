// Procedural nodes (noise, shapes, patterns) and UV nodes.
#include <algorithm>
#include <array>

#include "NodeLibrary.h"

namespace me::shadergraph {

namespace {
const PortType F = PortType::Float, V2 = PortType::Vec2, V3 = PortType::Vec3, V4 = PortType::Vec4;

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

void registerProceduralNodes(NodeLibrary& lib) {
    const std::string noise = "Procedural/Noise";
    {
        NodeDef d = node("proc.gradientnoise", "Gradient Noise", noise, "Smooth Perlin-style noise (0..1).");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Scale", F, {10, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = meGradientNoise($i0, $i1);";
        d.keywords = {"perlin", "noise"};
        lib.add(d);
    }
    {
        NodeDef d = node("proc.simplenoise", "Simple Noise", noise, "Value noise in three octaves (0..1).");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Scale", F, {500, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = meSimpleNoise($i0, $i1);";
        d.keywords = {"value noise", "noise"};
        lib.add(d);
    }
    {
        NodeDef d = node("proc.simplexnoise", "Simplex Noise", noise, "2D simplex noise (0..1): like gradient noise, fewer grid artifacts.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Scale", F, {10, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = meSimplexNoise($i0, $i1);";
        d.keywords = {"noise"};
        lib.add(d);
    }
    {
        NodeDef d = node("proc.fractalnoise", "Fractal Noise", noise, "Several octaves of gradient noise (fBm): clouds, terrain, smoke.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Scale", F, {5, 0, 0, 0}), in("Octaves", F, {4, 0, 0, 0}), in("Lacunarity", F, {2, 0, 0, 0}),
                    in("Gain", F, {0.5f, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = meFractalNoise($i0, $i1, (int)$i2, $i3, $i4);";
        d.keywords = {"fbm", "clouds", "noise", "octaves"};
        lib.add(d);
    }
    {
        NodeDef d = node("proc.voronoi", "Voronoi", noise, "Cell noise: distance to the nearest cell point, and a random value per cell.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Angle Offset", F, {2, 0, 0, 0}), in("Cell Density", F, {5, 0, 0, 0})};
        d.outputs = {out("Out", F), out("Cells", F)};
        d.code = "meVoronoi($i0, $i1, $i2, $o0, $o1);";
        d.keywords = {"cells", "worley", "noise"};
        lib.add(d);
    }

    const std::string shapes = "Procedural/Shapes";
    {
        NodeDef d = node("proc.ellipse", "Ellipse", shapes, "An anti-aliased ellipse in UV space.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Width", F, {0.5f, 0, 0, 0}), in("Height", F, {0.5f, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = meEllipse($i0, $i1, $i2);";
        d.stage = StageRule::FragmentOnly;
        d.keywords = {"circle"};
        lib.add(d);
    }
    {
        NodeDef d = node("proc.rectangle", "Rectangle", shapes, "An anti-aliased rectangle in UV space.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Width", F, {0.5f, 0, 0, 0}), in("Height", F, {0.5f, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = meRectangle($i0, $i1, $i2);";
        d.stage = StageRule::FragmentOnly;
        d.keywords = {"square", "box"};
        lib.add(d);
    }
    {
        NodeDef d = node("proc.roundedrectangle", "Rounded Rectangle", shapes, "A rectangle with rounded corners.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Width", F, {0.5f, 0, 0, 0}), in("Height", F, {0.5f, 0, 0, 0}), in("Radius", F, {0.1f, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = meRoundedRectangle($i0, $i1, $i2, $i3);";
        d.stage = StageRule::FragmentOnly;
        lib.add(d);
    }
    {
        NodeDef d = node("proc.polygon", "Polygon", shapes, "A regular polygon with any number of sides.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Sides", F, {6, 0, 0, 0}), in("Width", F, {0.5f, 0, 0, 0}), in("Height", F, {0.5f, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = mePolygon($i0, $i1, $i2, $i3);";
        d.stage = StageRule::FragmentOnly;
        d.keywords = {"hexagon", "triangle"};
        lib.add(d);
    }
    {
        NodeDef d = node("proc.checkerboard", "Checkerboard", "Procedural", "A two-color checkerboard (anti-aliased).");
        d.inputs = {inBound("UV", V2, Binding::UV0), color3("Color A", {0.2f, 0.2f, 0.2f, 0}), color3("Color B", {0.7f, 0.7f, 0.7f, 0}),
                    in("Frequency", V2, {1, 1, 0, 0})};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = meCheckerboard($i0, $i1, $i2, $i3);";
        d.stage = StageRule::FragmentOnly;
        d.keywords = {"checker", "grid", "pattern"};
        lib.add(d);
    }
}

void registerUvNodes(NodeLibrary& lib) {
    const std::string uv = "UV";
    {
        NodeDef d = node("uv.tilingoffset", "Tiling And Offset", uv, "UV x Tiling + Offset.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Tiling", V2, {1, 1, 0, 0}), in("Offset", V2)};
        d.outputs = {out("Out", V2)};
        d.code = "$o0 = meTilingAndOffset($i0, $i1, $i2);";
        d.keywords = {"scale", "tile", "scroll", "pan"};
        lib.add(d);
    }
    {
        NodeDef d = node("uv.rotate", "Rotate", uv, "Rotates UVs around a center.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Center", V2, {0.5f, 0.5f, 0, 0}), in("Rotation", F)};
        d.outputs = {out("Out", V2)};
        d.options = {choice("Unit", {"Radians", "Degrees"})};
        d.emit = [](EmitContext& c) {
            const std::string angle = c.choice("Unit") == 1 ? "radians(" + c.input(2) + ")" : c.input(2);
            c.line(c.output(0) + " = meRotateUV(" + c.input(0) + ", " + c.input(1) + ", " + angle + ");");
        };
        lib.add(d);
    }
    {
        NodeDef d = node("uv.twirl", "Twirl", uv, "A whirlpool distortion of UVs.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Center", V2, {0.5f, 0.5f, 0, 0}), in("Strength", F, {10, 0, 0, 0}), in("Offset", V2)};
        d.outputs = {out("Out", V2)};
        d.code = "$o0 = meTwirl($i0, $i1, $i2, $i3);";
        d.keywords = {"swirl"};
        lib.add(d);
    }
    {
        NodeDef d = node("uv.spherize", "Spherize", uv, "A fisheye distortion of UVs.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Center", V2, {0.5f, 0.5f, 0, 0}), in("Strength", V2, {10, 10, 0, 0}), in("Offset", V2)};
        d.outputs = {out("Out", V2)};
        d.code = "$o0 = meSpherize($i0, $i1, $i2, $i3);";
        d.keywords = {"fisheye", "bulge"};
        lib.add(d);
    }
    {
        NodeDef d = node("uv.radialshear", "Radial Shear", uv, "A wave-like radial distortion of UVs.");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Center", V2, {0.5f, 0.5f, 0, 0}), in("Strength", V2, {10, 10, 0, 0}), in("Offset", V2)};
        d.outputs = {out("Out", V2)};
        d.code = "$o0 = meRadialShear($i0, $i1, $i2, $i3);";
        lib.add(d);
    }
    {
        NodeDef d = node("uv.polar", "Polar Coordinates", uv, "UVs as (distance from center, angle around it).");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Center", V2, {0.5f, 0.5f, 0, 0}), in("Radial Scale", F, {1, 0, 0, 0}),
                    in("Length Scale", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", V2)};
        d.code = "$o0 = mePolarCoordinates($i0, $i1, $i2, $i3);";
        d.keywords = {"radial", "circular"};
        lib.add(d);
    }
    {
        NodeDef d = node("uv.flipbook", "Flipbook", uv, "UVs of one tile of a sprite sheet (animate Tile with Time).");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Width", F, {1, 0, 0, 0}), in("Height", F, {1, 0, 0, 0}), in("Tile", F)};
        d.outputs = {out("Out", V2)};
        d.options = {choice("Invert X", {"Off", "On"}), choice("Invert Y", {"Off", "On"}, 1)};
        d.code = "$o0 = meFlipbook($i0, $i1, $i2, $i3, $cInvertX, $cInvertY);";
        d.keywords = {"sprite sheet", "animation", "atlas"};
        lib.add(d);
    }
    {
        NodeDef d = node("uv.parallax", "Parallax Mapping", uv, "Shifts UVs by a height so flat surfaces look deep (bricks, stones).");
        d.inputs = {inBound("UV", V2, Binding::UV0), in("Height", F, {0.5f, 0, 0, 0}), in("Amplitude", F, {0.05f, 0, 0, 0})};
        d.outputs = {out("Out", V2)};
        d.code = "$o0 = meParallaxOffset($IN, $i0, $i1, $i2);";
        d.stage = StageRule::FragmentOnly;
        d.keywords = {"height", "depth"};
        lib.add(d);
    }
    {
        NodeDef d = node(kReliefNode, "Parallax Occlusion Mapping", uv,
                         "Relief from a height map: the UV the view meets it at (white lies on the mesh, black is Depth meters below). Read the material's "
                         "textures with it. Silhouettes: the outline of the relief on curved surfaces, and with Cut Edges at the sides of Edges in the mesh's UVs "
                         "(min x, min y, max x, max y); without them it is cheaper to draw. Shadows: how dark the relief's shadow on itself is.");
        d.inputs = {in("Height Map", PortType::Texture2D), inBound("UV", V2, Binding::UV0),    in("Depth", F, {0.05f, 0, 0, 0}),
                    in("Silhouettes", PortType::Bool, {1, 0, 0, 0}), in("Cut Edges", PortType::Bool), in("Edges", V4, {0, 0, 1, 1}),
                    in("Shadows", F, {1, 0, 0, 0})};
        d.outputs = {out("UV", V2), out("Height", F), out("Position", V3)};
        d.options = {choice("Channel", {"Red", "Green", "Blue", "Alpha"}), choice("Default", {"White", "Black", "Gray", "Normal"}),
                     choice("Filter", {"Point", "Linear", "Trilinear"}, 2), choice("Wrap", {"Repeat", "Clamp", "Mirror"})};
        d.emit = [](EmitContext& c) {
            static const char* const kChannels[] = {"float4(1, 0, 0, 0)", "float4(0, 1, 0, 0)", "float4(0, 0, 1, 0)", "float4(0, 0, 0, 1)"};
            c.global(kReliefInclude, "#include \"me_relief.slang\"");
            const std::string uvOut = c.output(0);
            // (Sample Texture 2D reads with these slopes: the UV jumps from pixel to pixel)
            c.line("float2 " + uvOut + "_dx, " + uvOut + "_dy;");
            c.line(uvOut + " = meReliefMapping(IN, " + c.texture(0) + ", " + c.texel(0) + ", " + kChannels[std::clamp(c.choice("Channel"), 0, 3)] + ", " + c.input(1) +
                   ", " + c.input(2) + ", " + c.input(3) + ", " + c.input(4) + ", " + c.input(5) + ", " + c.input(6) + ", " + c.output(1) + ", " + uvOut + "_dx, " +
                   uvOut + "_dy);");
            c.line(c.output(2) + " = IN.positionWS + meReliefOffset;");
        };
        d.stage = StageRule::FragmentOnly;
        d.keywords = {"relief", "height", "depth", "displacement", "silhouette", "spom", "pom"};
        lib.add(d);
    }
}

}  // namespace me::shadergraph

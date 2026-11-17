// Math nodes: basic, advanced, range, round, trigonometry, vector, interpolation, derivatives,
// matrices and waves.
#include <algorithm>
#include <array>

#include "NodeLibrary.h"

namespace me::shadergraph {

namespace {
const PortType F = PortType::Float, V2 = PortType::Vec2, V3 = PortType::Vec3, V4 = PortType::Vec4, D = PortType::Dynamic,
               DM = PortType::DynamicMatrix, M2 = PortType::Mat2, M3 = PortType::Mat3, M4 = PortType::Mat4;

void simple(NodeLibrary& lib, const std::string& id, const std::string& name, const std::string& category, const std::string& description,
            std::vector<PortDef> inputs, std::vector<PortDef> outputs, const std::string& code, std::vector<std::string> keywords = {},
            StageRule stage = StageRule::Any) {
    NodeDef d;
    d.id = id;
    d.name = name;
    d.category = category;
    d.description = description;
    d.inputs = std::move(inputs);
    d.outputs = std::move(outputs);
    d.code = code;
    d.keywords = std::move(keywords);
    d.stage = stage;
    lib.add(std::move(d));
}

// One dynamic input -> one dynamic output: "$o0 = fn($i0);"
void unary(NodeLibrary& lib, const std::string& id, const std::string& name, const std::string& category, const std::string& fn,
           const std::string& description, std::vector<std::string> keywords = {}, std::array<float, 4> value = {0, 0, 0, 0}) {
    simple(lib, id, name, category, description, {in("In", D, value)}, {out("Out", D)}, "$o0 = " + fn + "($i0);", std::move(keywords));
}
}  // namespace

void registerMathNodes(NodeLibrary& lib) {
    // ------------------------------------------------------------------ Math/Basic
    const std::string basic = "Math/Basic";
    simple(lib, "math.add", "Add", basic, "A + B", {in("A", D), in("B", D, {1, 1, 1, 1})}, {out("Out", D)}, "$o0 = $i0 + $i1;", {"plus", "sum", "+"});
    simple(lib, "math.subtract", "Subtract", basic, "A - B", {in("A", D, {1, 1, 1, 1}), in("B", D, {1, 1, 1, 1})}, {out("Out", D)}, "$o0 = $i0 - $i1;",
           {"minus", "-"});
    simple(lib, "math.multiply", "Multiply", basic, "A x B (component by component)", {in("A", D, {1, 1, 1, 1}), in("B", D, {2, 2, 2, 2})},
           {out("Out", D)}, "$o0 = $i0 * $i1;", {"times", "*", "scale"});
    simple(lib, "math.divide", "Divide", basic, "A / B", {in("A", D, {1, 1, 1, 1}), in("B", D, {2, 2, 2, 2})}, {out("Out", D)}, "$o0 = $i0 / $i1;",
           {"/"});
    simple(lib, "math.power", "Power", basic, "A to the power of B", {in("A", D, {1, 1, 1, 1}), in("B", D, {2, 2, 2, 2})}, {out("Out", D)},
           "$o0 = pow($i0, $i1);", {"pow", "exponent"});
    unary(lib, "math.sqrt", "Square Root", basic, "sqrt", "Square root of the input.", {"sqrt"}, {1, 1, 1, 1});

    // ------------------------------------------------------------------ Math/Advanced
    const std::string adv = "Math/Advanced";
    unary(lib, "math.abs", "Absolute", adv, "abs", "Absolute value.", {"abs"});
    {
        NodeDef d;
        d.id = "math.exp";
        d.name = "Exponential";
        d.category = adv;
        d.description = "e or 2 to the power of the input.";
        d.inputs = {in("In", D, {1, 1, 1, 1})};
        d.outputs = {out("Out", D)};
        d.options = {choice("Base", {"BaseE", "Base2"})};
        d.emit = [](EmitContext& c) { c.line(c.output(0) + " = " + (c.choice("Base") == 1 ? "exp2(" : "exp(") + c.input(0) + ");"); };
        d.keywords = {"exp"};
        lib.add(d);
    }
    simple(lib, "math.length", "Length", adv, "Length of a vector.", {in("In", D)}, {out("Out", F)}, "$o0 = length($i0);", {"magnitude"});
    {
        NodeDef d;
        d.id = "math.log";
        d.name = "Log";
        d.category = adv;
        d.description = "Logarithm (base e, 2 or 10).";
        d.inputs = {in("In", D, {1, 1, 1, 1})};
        d.outputs = {out("Out", D)};
        d.options = {choice("Base", {"BaseE", "Base2", "Base10"})};
        d.emit = [](EmitContext& c) {
            static const char* fn[] = {"log(", "log2(", "log10("};
            c.line(c.output(0) + " = " + fn[std::clamp(c.choice("Base"), 0, 2)] + c.input(0) + ");");
        };
        d.keywords = {"logarithm"};
        lib.add(d);
    }
    simple(lib, "math.modulo", "Modulo", adv, "Remainder of A / B.", {in("A", D), in("B", D, {1, 1, 1, 1})}, {out("Out", D)}, "$o0 = meModulo($i0, $i1);",
           {"mod", "fmod", "%"});
    unary(lib, "math.negate", "Negate", adv, "-", "The input times -1.", {"minus", "invert sign"});
    unary(lib, "math.normalize", "Normalize", adv, "normalize", "The vector scaled to length 1.", {"unit"});
    simple(lib, "math.posterize", "Posterize", adv, "Snaps the input to a number of steps.", {in("In", D), in("Steps", D, {4, 4, 4, 4})}, {out("Out", D)},
           "$o0 = mePosterize($i0, $i1);", {"steps", "quantize"});
    {
        NodeDef d;
        d.id = "math.reciprocal";
        d.name = "Reciprocal";
        d.category = adv;
        d.description = "1 / input.";
        d.inputs = {in("In", D, {1, 1, 1, 1})};
        d.outputs = {out("Out", D)};
        d.options = {choice("Method", {"Default", "Fast"})};
        d.emit = [](EmitContext& c) { c.line(c.output(0) + " = " + (c.choice("Method") == 1 ? "rcp(" : "1.0 / (") + c.input(0) + ");"); };
        lib.add(d);
    }
    unary(lib, "math.rsqrt", "Reciprocal Square Root", adv, "rsqrt", "1 / sqrt(input).", {"rsqrt", "inverse square root"}, {1, 1, 1, 1});

    // ------------------------------------------------------------------ Math/Range
    const std::string range = "Math/Range";
    simple(lib, "math.clamp", "Clamp", range, "Limits the input to [Min, Max].", {in("In", D), in("Min", D), in("Max", D, {1, 1, 1, 1})}, {out("Out", D)},
           "$o0 = clamp($i0, $i1, $i2);", {"limit"});
    unary(lib, "math.frac", "Fraction", range, "frac", "The part after the decimal point.", {"frac", "fractional"});
    simple(lib, "math.max", "Maximum", range, "The bigger of A and B.", {in("A", D), in("B", D)}, {out("Out", D)}, "$o0 = max($i0, $i1);", {"max"});
    simple(lib, "math.min", "Minimum", range, "The smaller of A and B.", {in("A", D), in("B", D)}, {out("Out", D)}, "$o0 = min($i0, $i1);", {"min"});
    simple(lib, "math.oneminus", "One Minus", range, "1 - input.", {in("In", D, {1, 1, 1, 1})}, {out("Out", D)}, "$o0 = 1.0 - $i0;", {"invert", "1-"});
    simple(lib, "math.randomrange", "Random Range", range, "A pseudo-random number in [Min, Max] from a seed.",
           {inBound("Seed", V2, Binding::UV0), in("Min", F), in("Max", F, {1, 0, 0, 0})}, {out("Out", F)}, "$o0 = meRandomRange($i0, $i1, $i2);",
           {"random", "hash"});
    simple(lib, "math.remap", "Remap", range, "Maps the input from one range to another.",
           {in("In", D), in("In Min Max", V2, {-1, 1, 0, 0}), in("Out Min Max", V2, {0, 1, 0, 0})}, {out("Out", D)}, "$o0 = meRemap($i0, $i1, $i2);",
           {"map", "range"});
    unary(lib, "math.saturate", "Saturate", range, "saturate", "Clamps to [0, 1].", {"clamp01"});

    // ------------------------------------------------------------------ Math/Round
    const std::string round = "Math/Round";
    unary(lib, "math.ceil", "Ceiling", round, "ceil", "Rounds up.", {"ceil"});
    unary(lib, "math.floor", "Floor", round, "floor", "Rounds down.");
    unary(lib, "math.round", "Round", round, "round", "Rounds to the nearest whole number.");
    unary(lib, "math.sign", "Sign", round, "sign", "-1, 0 or 1.");
    simple(lib, "math.step", "Step", round, "1 where In >= Edge, else 0.", {in("Edge", D, {1, 1, 1, 1}), in("In", D)}, {out("Out", D)},
           "$o0 = step($i0, $i1);", {"threshold"});
    unary(lib, "math.trunc", "Truncate", round, "trunc", "Drops the part after the decimal point.", {"trunc"});

    // ------------------------------------------------------------------ Math/Trigonometry
    const std::string trig = "Math/Trigonometry";
    unary(lib, "math.sin", "Sine", trig, "sin", "Sine (radians).", {"sin"});
    unary(lib, "math.cos", "Cosine", trig, "cos", "Cosine (radians).", {"cos"});
    unary(lib, "math.tan", "Tangent", trig, "tan", "Tangent (radians).", {"tan"});
    unary(lib, "math.asin", "Arcsine", trig, "asin", "Inverse sine.", {"asin"});
    unary(lib, "math.acos", "Arccosine", trig, "acos", "Inverse cosine.", {"acos"});
    unary(lib, "math.atan", "Arctangent", trig, "atan", "Inverse tangent.", {"atan"});
    simple(lib, "math.atan2", "Arctangent2", trig, "Angle of the vector (B, A) in radians.", {in("A", D), in("B", D, {1, 1, 1, 1})}, {out("Out", D)},
           "$o0 = atan2($i0, $i1);", {"atan2", "angle"});
    unary(lib, "math.sinh", "Hyperbolic Sine", trig, "sinh", "Hyperbolic sine.", {"sinh"});
    unary(lib, "math.cosh", "Hyperbolic Cosine", trig, "cosh", "Hyperbolic cosine.", {"cosh"});
    unary(lib, "math.tanh", "Hyperbolic Tangent", trig, "tanh", "Hyperbolic tangent.", {"tanh"});
    unary(lib, "math.radians", "Degrees To Radians", trig, "radians", "Degrees -> radians.", {"radians"});
    unary(lib, "math.degrees", "Radians To Degrees", trig, "degrees", "Radians -> degrees.", {"degrees"});

    // ------------------------------------------------------------------ Math/Vector
    const std::string vec = "Math/Vector";
    simple(lib, "math.cross", "Cross Product", vec, "Vector perpendicular to A and B.", {in("A", V3, {1, 0, 0, 0}), in("B", V3, {0, 1, 0, 0})},
           {out("Out", V3)}, "$o0 = cross($i0, $i1);", {"cross"});
    simple(lib, "math.dot", "Dot Product", vec, "A . B", {in("A", D), in("B", D)}, {out("Out", F)}, "$o0 = dot($i0, $i1);", {"dot"});
    simple(lib, "math.distance", "Distance", vec, "Distance between two points.", {in("A", D), in("B", D)}, {out("Out", F)}, "$o0 = distance($i0, $i1);");
    simple(lib, "math.projection", "Projection", vec, "A projected onto B.", {in("A", D), in("B", D, {0, 1, 0, 0})}, {out("Out", D)},
           "$o0 = meProjection($i0, $i1);", {"project"});
    simple(lib, "math.rejection", "Rejection", vec, "The part of A perpendicular to B.", {in("A", D), in("B", D, {0, 1, 0, 0})}, {out("Out", D)},
           "$o0 = meRejection($i0, $i1);");
    simple(lib, "math.reflect", "Reflection", vec, "In reflected about Normal.", {in("In", D), inBound("Normal", D, Binding::NormalWS)},
           {out("Out", D)}, "$o0 = reflect($i0, $i1);", {"reflect"});
    {
        NodeDef d;
        d.id = "math.refract";
        d.name = "Refract";
        d.category = vec;
        d.description = "Incident direction bent by the change of index of refraction.";
        d.inputs = {in("Incident", V3), inBound("Normal", V3, Binding::NormalWS), in("IOR Source", F, {1, 0, 0, 0}), in("IOR Medium", F, {1.5f, 0, 0, 0})};
        d.outputs = {out("Refracted", V3), out("Intensity", F)};
        d.code = "$o0 = refract(meNormalizeInput($i0), meNormalizeInput($i1), $i2 / $i3);\n$o1 = length($o0) > 0.0 ? 1.0 : 0.0;";
        d.keywords = {"ior", "glass", "water"};
        lib.add(d);
    }
    simple(lib, "math.fresnel", "Fresnel Effect", vec, "Brighter where the surface faces away from the camera (rim light).",
           {inBound("Normal", V3, Binding::NormalWS), inBound("View Dir", V3, Binding::ViewDirWS), in("Power", F, {1, 0, 0, 0})}, {out("Out", F)},
           "$o0 = meFresnel($i0, $i1, $i2);", {"rim", "fresnel"});
    {
        NodeDef d;
        d.id = "math.rotateaxis";
        d.name = "Rotate About Axis";
        d.category = vec;
        d.description = "Rotates a vector around an axis.";
        d.inputs = {in("In", V3), in("Axis", V3, {0, 1, 0, 0}), in("Rotation", F)};
        d.outputs = {out("Out", V3)};
        d.options = {choice("Unit", {"Radians", "Degrees"})};
        d.emit = [](EmitContext& c) {
            const std::string angle = c.choice("Unit") == 1 ? "radians(" + c.input(2) + ")" : c.input(2);
            c.line(c.output(0) + " = meRotateAboutAxis(" + c.input(0) + ", " + c.input(1) + ", " + angle + ");");
        };
        d.keywords = {"rotate", "spin"};
        lib.add(d);
    }
    simple(lib, "math.spheremask", "Sphere Mask", vec, "1 inside a sphere around Center, fading over Hardness.",
           {inBound("Coords", D, Binding::PositionWS), in("Center", D), in("Radius", F, {0.5f, 0, 0, 0}), in("Hardness", F, {0.5f, 0, 0, 0})},
           {out("Out", D)}, "$o0 = meSphereMask($i0, $i1, $i2, $i3);", {"radius", "mask"});
    {
        NodeDef d;
        d.id = "math.transform";
        d.name = "Transform";
        d.category = vec;
        d.description = "Converts a position or direction between spaces (object, world, view, tangent, clip, screen).";
        d.inputs = {inBound("In", V3, Binding::PositionOS)};
        d.outputs = {out("Out", V3)};
        d.options = {choice("From", {"Object", "World", "View", "Tangent", "Absolute World"}),
                     choice("To", {"Object", "World", "View", "Tangent", "Absolute World", "Clip", "Screen"}, 1),
                     choice("Type", {"Position", "Direction", "Normal"})};
        d.code = "$o0 = meTransform($IN, $i0, $cFrom, $cTo, $cType);";
        d.keywords = {"space", "object to world", "world to view"};
        lib.add(d);
    }

    // ------------------------------------------------------------------ Math/Interpolation
    const std::string interp = "Math/Interpolation";
    simple(lib, "math.lerp", "Lerp", interp, "A + (B - A) x T", {in("A", D), in("B", D, {1, 1, 1, 1}), in("T", D)}, {out("Out", D)},
           "$o0 = lerp($i0, $i1, $i2);", {"mix", "blend", "interpolate"});
    simple(lib, "math.inverselerp", "Inverse Lerp", interp, "Where T lies between A and B (0..1).", {in("A", D), in("B", D, {1, 1, 1, 1}), in("T", D)},
           {out("Out", D)}, "$o0 = meInverseLerp($i0, $i1, $i2);");
    simple(lib, "math.smoothstep", "Smoothstep", interp, "Smooth 0 -> 1 between Edge1 and Edge2.",
           {in("Edge1", D), in("Edge2", D, {1, 1, 1, 1}), in("In", D)}, {out("Out", D)}, "$o0 = smoothstep($i0, $i1, $i2);", {"smooth"});

    // ------------------------------------------------------------------ Math/Derivative (fragment)
    const std::string deriv = "Math/Derivative";
    simple(lib, "math.ddx", "DDX", deriv, "Change of the input to the next pixel horizontally.", {in("In", D)}, {out("Out", D)}, "$o0 = ddx($i0);",
           {"derivative"}, StageRule::FragmentOnly);
    simple(lib, "math.ddy", "DDY", deriv, "Change of the input to the next pixel vertically.", {in("In", D)}, {out("Out", D)}, "$o0 = ddy($i0);",
           {"derivative"}, StageRule::FragmentOnly);
    simple(lib, "math.ddxy", "DDXY", deriv, "abs(ddx) + abs(ddy) (fwidth).", {in("In", D)}, {out("Out", D)}, "$o0 = fwidth($i0);", {"fwidth"},
           StageRule::FragmentOnly);

    // ------------------------------------------------------------------ Math/Matrix
    const std::string mat = "Math/Matrix";
    {
        NodeDef d;
        d.id = "math.matrixconstruct";
        d.name = "Matrix Construction";
        d.category = mat;
        d.description = "Builds matrices from four vectors (as rows or as columns).";
        d.inputs = {in("M0", V4, {1, 0, 0, 0}), in("M1", V4, {0, 1, 0, 0}), in("M2", V4, {0, 0, 1, 0}), in("M3", V4, {0, 0, 0, 1})};
        d.outputs = {out("4x4", M4), out("3x3", M3), out("2x2", M2)};
        d.options = {choice("Mode", {"Row", "Column"})};
        d.emit = [](EmitContext& c) {
            const std::string m = "float4x4(" + c.input(0) + ", " + c.input(1) + ", " + c.input(2) + ", " + c.input(3) + ")";
            c.line(c.output(0) + " = " + (c.choice("Mode") == 1 ? "transpose(" + m + ")" : m) + ";");
            c.line(c.output(1) + " = (float3x3)" + c.output(0) + ";");
            c.line(c.output(2) + " = (float2x2)" + c.output(0) + ";");
        };
        lib.add(d);
    }
    {
        NodeDef d;
        d.id = "math.matrixsplit";
        d.name = "Matrix Split";
        d.category = mat;
        d.description = "The rows (or columns) of a matrix as vectors.";
        d.inputs = {in("In", DM)};
        d.outputs = {out("M0", V4), out("M1", V4), out("M2", V4), out("M3", V4)};
        d.options = {choice("Mode", {"Row", "Column"})};
        d.emit = [](EmitContext& c) {
            const PortType t = c.inputType(0);
            const int n = t == PortType::Mat2 ? 2 : t == PortType::Mat3 ? 3 : 4;
            const std::string m = c.choice("Mode") == 1 ? "transpose(" + c.input(0) + ")" : c.input(0);
            c.line("{ " + std::string(typeName(t)) + " m_" + c.unique() + " = " + m + ";");
            for (int r = 0; r < n; ++r) {
                std::string row = "m_" + c.unique() + "[" + std::to_string(r) + "]";
                if (n == 2) row = "float4(" + row + ", 0, 0)";
                if (n == 3) row = "float4(" + row + ", 0)";
                c.line("  " + c.output(r) + " = " + row + ";");
            }
            c.line("}");
        };
        lib.add(d);
    }
    simple(lib, "math.determinant", "Matrix Determinant", mat, "Determinant of a matrix.", {in("In", DM)}, {out("Out", F)}, "$o0 = determinant($i0);");
    {
        NodeDef d;
        d.id = "math.transpose";
        d.name = "Matrix Transpose";
        d.category = mat;
        d.description = "Rows become columns.";
        d.inputs = {in("In", DM)};
        d.outputs = {out("Out", DM)};
        d.code = "$o0 = transpose($i0);";
        lib.add(d);
    }
    {
        NodeDef d;
        d.id = "math.matrixmultiply";
        d.name = "Matrix Multiply";
        d.category = mat;
        d.description = "A x B (matrix product).";
        d.inputs = {in("A", DM), in("B", DM)};
        d.outputs = {out("Out", DM)};
        d.code = "$o0 = mul($i0, $i1);";
        lib.add(d);
    }
    {
        NodeDef d;
        d.id = "math.matrixvector";
        d.name = "Multiply Matrix By Vector";
        d.category = mat;
        d.description = "Matrix x vector (W = 1 transforms a position, W = 0 a direction).";
        d.inputs = {in("Matrix", M4), in("Vector", V3), in("W", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", V4), out("XYZ", V3)};
        d.code = "$o0 = mul($i0, float4($i1, $i2));\n$o1 = $o0.xyz;";
        d.keywords = {"transform by matrix", "mul"};
        lib.add(d);
    }

    // ------------------------------------------------------------------ Math/Wave
    const std::string wave = "Math/Wave";
    simple(lib, "math.noisesine", "Noise Sine Wave", wave, "A sine wave with noise on top.", {in("In", D), in("Min Max", V2, {-0.5f, 0.5f, 0, 0})},
           {out("Out", D)}, "$o0 = meNoiseSineWave($i0, $i1);");
    unary(lib, "math.sawtooth", "Sawtooth Wave", wave, "meSawtoothWave", "A sawtooth wave (-1..1).");
    unary(lib, "math.square", "Square Wave", wave, "meSquareWave", "A square wave (-1 or 1).");
    unary(lib, "math.triangle", "Triangle Wave", wave, "meTriangleWave", "A triangle wave (-1..1).");
}

}  // namespace me::shadergraph

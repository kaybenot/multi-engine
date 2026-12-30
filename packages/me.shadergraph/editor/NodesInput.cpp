// Master nodes, inputs (constants, geometry, engine values: camera, sun, time, matrices),
// properties and textures.
#include <algorithm>
#include <array>

#include "CodeGen.h"
#include "NodeLibrary.h"

namespace me::shadergraph {

namespace {
const PortType F = PortType::Float, V2 = PortType::Vec2, V3 = PortType::Vec3, V4 = PortType::Vec4, B = PortType::Bool,
               M4 = PortType::Mat4, TEX = PortType::Texture2D;

NodeDef node(const std::string& id, const std::string& name, const std::string& category, const std::string& description) {
    NodeDef d;
    d.id = id;
    d.name = name;
    d.category = category;
    d.description = description;
    return d;
}

// The spaces of Position / Normal / Tangent / ... nodes.
const std::vector<std::string> kSpaces = {"Object", "World", "View", "Tangent", "Absolute World"};

// Tangent-space version of a world vector.
std::string toTangent(const std::string& w) { return "float3(dot(" + w + ", IN.tangentWS), dot(" + w + ", IN.bitangentWS), dot(" + w + ", IN.normalWS))"; }
}  // namespace

void registerMasterNodes(NodeLibrary& lib) {
    NodeDef v = node("master.vertex", "Vertex", "Master",
                     "Where each vertex is, in object space. The engine turns it into world and screen position by itself: leave it "
                     "unconnected unless you want to move vertices (wind, waves, ...).");
    v.inputs = {inBound("Position", V3, Binding::PositionOS), inBound("Normal", V3, Binding::NormalOS), inBound("Tangent", V3, Binding::TangentOS)};
    v.hidden = true;
    v.removable = false;
    lib.add(v);

    NodeDef f = node("master.fragment", "Fragment", "Master",
                     "The surface of each pixel. Lit: lighting from the scene's sun and ambient light is applied. Unlit: Base Color is "
                     "the final color. The surface type in the graph settings (skin, leaves, clear coat, cloth, glass) adds inputs of its own.");
    PortDef normal = in("Normal (Tangent Space)", V3, {0, 0, 1});
    const auto color = [](const char* name, std::array<float, 4> value) {
        PortDef p = in(name, V3, value);
        p.color = true;
        return p;
    };
    const PortDef emission = color("Emission", {0, 0, 0});
    f.inputs = {inBound("Base Color", V3, Binding::TintedColor),
                normal,
                in("Metallic", F, {0, 0, 0, 0}),
                in("Smoothness", F, {0.5f, 0, 0, 0}),
                emission,
                in("Ambient Occlusion", F, {1, 0, 0, 0}),
                inBound("Alpha", F, Binding::TintedAlpha),
                in("Alpha Clip Threshold", F, {0.5f, 0, 0, 0}),
                // one surface type each (kSurfaceInputs in Graph.h)
                in("Coat", F, {1, 0, 0, 0}),
                in("Coat Smoothness", F, {0.95f, 0, 0, 0}),
                color("Sheen Color", {0.6f, 0.6f, 0.6f, 0}),
                in("Sheen Roughness", F, {0.5f, 0, 0, 0}),
                in("Subsurface", F, {1, 0, 0, 0}),
                color("Subsurface Color", {1, 0.62f, 0.48f, 0}),
                in("Thickness", F, {1, 0, 0, 0}),
                in("Translucency", F, {0.7f, 0, 0, 0}),
                color("Translucency Color", {1, 1, 1, 0}),
                in("Transmission", F, {1, 0, 0, 0}),
                in("Index of Refraction", F, {1.5f, 0, 0, 0}),
                in("Glass Thickness", F, {0, 0, 0, 0}),
                color("Absorption Color", {1, 1, 1, 0}),
                in("Absorption Distance", F, {1, 0, 0, 0})};
    f.hidden = true;
    f.removable = false;
    lib.add(f);
}

const std::vector<EngineInput>& engineInputs() {
    static const std::vector<EngineInput> inputs = {
        {"camera.position", "Camera", "Position", V3, "meFrame.cameraPos.xyz", "World position of the camera."},
        {"camera.direction", "Camera", "Direction", V3, "meFrame.cameraDir.xyz", "Where the camera looks (world, normalized)."},
        {"camera.viewdir", "Camera", "View Direction", V3, "IN.viewDirWS", "From this point towards the camera (world, normalized)."},
        {"camera.near", "Camera", "Near Plane", F, "meFrame.cameraParams.x", ""},
        {"camera.far", "Camera", "Far Plane", F, "meFrame.cameraParams.y", ""},
        {"camera.fov", "Camera", "Field Of View", F, "meFrame.cameraDir.w", "Vertical, radians."},
        {"camera.aspect", "Camera", "Aspect", F, "meFrame.cameraParams.w", "Width / height."},
        {"camera.ortho", "Camera", "Orthographic", F, "meFrame.cameraPos.w", "1 for an orthographic camera."},
        {"mainlight.direction", "Main Light", "Direction", V3, "meMainLightDirection()", "Towards the sun (world, normalized)."},
        {"mainlight.color", "Main Light", "Color", V3, "meMainLightColor()", "Linear color x intensity."},
        {"mainlight.intensity", "Main Light", "Intensity", F, "meFrame.sunDir.w", ""},
        {"mainlight.ndotl", "Main Light", "N dot L", F, "dot(IN.normalWS, meMainLightDirection())", "-1..1, for toon / custom lighting."},
        {"mainlight.shadow", "Main Light", "Shadow", F, "meMainLightShadow(IN.positionWS, IN.normalWS)",
         "1 = lit, 0 = in the main light's shadow (cascaded shadow maps; 1 when shadows are off)."},
        {"lights.diffuse", "Lights", "Additional Diffuse", V3, "meAdditionalLightsLit(IN.positionWS, IN.normalWS)",
         "Point, spot and area lights at this point: color x attenuation x N.L (clustered)."},
        {"lights.radiance", "Lights", "Additional Radiance", V3, "meAdditionalLightsRadiance(IN.positionWS, IN.normalWS)",
         "The same without N.L."},
        {"lights.count", "Lights", "Light Count", F, "meFrame.clusterDepth.z", "Lights in this view (besides the main light)."},
        {"ambient.color", "Ambient", "Color", V3, "meBaseIrradiance(meBaseLightOf(IN), IN.positionWS, IN.normalWS)", "Ambient light for the surface normal."},
        {"ambient.sky", "Ambient", "Sky", V3, "meFrame.ambientSky.rgb", ""},
        {"ambient.equator", "Ambient", "Equator", V3, "meFrame.ambientEquator.rgb", ""},
        {"ambient.ground", "Ambient", "Ground", V3, "meFrame.ambientGround.rgb", ""},
        {"ambient.indirect", "Ambient", "Indirect Light", V3, "meIndirectDiffuse(meBaseLightOf(IN), IN.positionWS, IN.normalWS)",
         "Diffuse light from the surroundings: screen-space GI when the map has it, else the ambient light x AO."},
        {"time.time", "Time", "Time", F, "meFrame.time.x", "Seconds."},
        {"time.sin", "Time", "Sine Time", F, "meFrame.time.y", ""},
        {"time.cos", "Time", "Cosine Time", F, "meFrame.time.z", ""},
        {"time.delta", "Time", "Delta Time", F, "meFrame.time.w", ""},
        {"screen.size", "Screen", "Size", V2, "meFrame.screen.xy", "Render target in pixels."},
        {"screen.texel", "Screen", "Texel Size", V2, "meFrame.screen.zw", "1 / size."},
        {"screen.position", "Screen", "Position", V2, "IN.screenPos.xy", "0..1 on screen (0,0 = bottom left)."},
        {"object.position", "Object", "Position", V3, "IN.instance.position", "The entity's position (world)."},
        {"object.scale", "Object", "Scale", V3, "IN.instance.scale", ""},
        {"object.tint", "Object", "Tint", V4, "IN.instance.tint", "The Model's tint (linear)."},
        {"matrix.model", "Matrices", "Model", M4, "meModelMatrix(IN.instance)", "Object -> world."},
        {"matrix.invmodel", "Matrices", "Inverse Model", M4, "meInverseModelMatrix(IN.instance)", "World -> object."},
        {"matrix.view", "Matrices", "View", M4, "meViewMatrix()", "World -> view."},
        {"matrix.projection", "Matrices", "Projection", M4, "meProjMatrix()", "View -> clip."},
        {"matrix.viewprojection", "Matrices", "View Projection", M4, "meViewProjMatrix()", "World -> clip."},
        {"matrix.invview", "Matrices", "Inverse View", M4, "meInvViewMatrix()", ""},
        {"matrix.invprojection", "Matrices", "Inverse Projection", M4, "meInvProjMatrix()", ""},
        {"matrix.invviewprojection", "Matrices", "Inverse View Projection", M4, "meInvViewProjMatrix()", ""},
    };
    return inputs;
}

const EngineInput* findEngineInput(const std::string& id) {
    for (const EngineInput& e : engineInputs())
        if (e.id == id) return &e;
    return nullptr;
}

void registerInputNodes(NodeLibrary& lib) {
    // One engine value (dragged from the Engine Inputs list under the blackboard).
    {
        NodeDef d = node("engine", "Engine Input", "Input/Scene", "A value the engine provides (camera, lights, time, ...).");
        d.hidden = true;
        d.options = {OptionDef{"Input", {}, 0, "", false}};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            ins.clear();
            auto it = n.texts.find("Input");
            const EngineInput* e = it != n.texts.end() ? findEngineInput(it->second) : nullptr;
            outs = {out(e ? e->name : std::string("Out"), e ? e->type : F)};
        };
        d.emit = [](EmitContext& c) {
            const EngineInput* e = findEngineInput(c.text("Input"));
            if (!e) {
                c.error("unknown engine input '" + c.text("Input") + "'");
                return;
            }
            c.line(c.output(0) + " = " + e->expression + ";");
        };
        lib.add(d);
    }

    // ------------------------------------------------------------------ Input/Basic
    {
        NodeDef d = node("input.float", "Float", "Input/Basic", "A constant number.");
        d.inputs = {in("X", F)};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = $i0;";
        d.keywords = {"vector1", "number", "value", "constant"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.vector2", "Vector 2", "Input/Basic", "A constant 2-component vector.");
        d.inputs = {in("X", F), in("Y", F)};
        d.outputs = {out("Out", V2)};
        d.code = "$o0 = float2($i0, $i1);";
        lib.add(d);
    }
    {
        NodeDef d = node("input.vector3", "Vector 3", "Input/Basic", "A constant 3-component vector.");
        d.inputs = {in("X", F), in("Y", F), in("Z", F)};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = float3($i0, $i1, $i2);";
        lib.add(d);
    }
    {
        NodeDef d = node("input.vector4", "Vector 4", "Input/Basic", "A constant 4-component vector.");
        d.inputs = {in("X", F), in("Y", F), in("Z", F), in("W", F)};
        d.outputs = {out("Out", V4)};
        d.code = "$o0 = float4($i0, $i1, $i2, $i3);";
        lib.add(d);
    }
    {
        NodeDef d = node("input.color", "Color", "Input/Basic",
                         "A constant color (picked in sRGB, used in linear space). Intensity above 1 makes HDR colors for emission.");
        d.inputs = {inColor("Color", {1, 1, 1, 1}), in("Intensity", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", V4)};
        d.code = "$o0 = float4(($i0).rgb * $i1, ($i0).a);";
        lib.add(d);
    }
    {
        NodeDef d = node("input.boolean", "Boolean", "Input/Basic", "A constant true / false.");
        d.inputs = {in("Value", B)};
        d.outputs = {out("Out", B)};
        d.code = "$o0 = $i0;";
        lib.add(d);
    }
    {
        NodeDef d = node("input.integer", "Integer", "Input/Basic", "A whole number.");
        d.inputs = {in("Value", F)};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = round($i0);";
        d.keywords = {"int"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.slider", "Slider", "Input/Basic", "A number limited to a range.");
        d.inputs = {in("Value", F, {0.5f, 0, 0, 0}), in("Min", F), in("Max", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", F)};
        d.code = "$o0 = clamp($i0, $i1, $i2);";
        lib.add(d);
    }
    {
        NodeDef d = node("input.time", "Time", "Input/Basic", "Seconds since the game (or the editor) started; with sine / cosine of it and the frame time.");
        d.outputs = {out("Time", F), out("Sine Time", F), out("Cosine Time", F), out("Delta Time", F), out("Smooth Delta", F)};
        d.code = "$o0 = meFrame.time.x;\n$o1 = meFrame.time.y;\n$o2 = meFrame.time.z;\n$o3 = meFrame.time.w;\n$o4 = meFrame.time.w;";
        d.keywords = {"animation", "seconds"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.constant", "Constant", "Input/Basic", "A mathematical constant.");
        d.options = {choice("Constant", {"PI", "TAU", "PHI", "E", "SQRT2"})};
        d.outputs = {out("Out", F)};
        d.emit = [](EmitContext& c) {
            static const char* values[] = {"3.1415926", "6.28318530", "1.618034", "2.718282", "1.414214"};
            c.line(c.output(0) + " = " + values[std::clamp(c.choice("Constant"), 0, 4)] + ";");
        };
        d.keywords = {"pi", "tau"};
        lib.add(d);
    }
    for (int size = 2; size <= 4; ++size) {
        const std::string n = std::to_string(size);
        NodeDef d = node("input.matrix" + n, "Matrix " + n + "x" + n, "Input/Matrix", "A constant matrix built from its rows (identity by default).");
        const PortType row = vectorOf(size);
        for (int r = 0; r < size; ++r) {
            std::array<float, 4> v{0, 0, 0, 0};
            v[static_cast<size_t>(r)] = 1;
            d.inputs.push_back(in("Row " + std::to_string(r), row, v));
        }
        d.outputs = {out("Out", size == 2 ? PortType::Mat2 : size == 3 ? PortType::Mat3 : M4)};
        std::string code = "$o0 = float" + n + "x" + n + "(";
        for (int r = 0; r < size; ++r) code += (r ? ", $i" : "$i") + std::to_string(r);
        d.code = code + ");";
        lib.add(d);
    }

    // ------------------------------------------------------------------ Input/Geometry
    {
        NodeDef d = node("input.position", "Position", "Input/Geometry", "Position of the vertex or pixel in the chosen space.");
        d.options = {choice("Space", kSpaces, 1)};
        d.outputs = {out("Out", V3)};
        d.emit = [](EmitContext& c) {
            const std::string o = c.output(0);
            switch (c.choice("Space")) {
                case 0: c.line(o + " = IN.positionOS;"); break;
                case 2: c.line(o + " = meWorldToView(IN.positionWS);"); break;
                case 3: c.line(o + " = " + toTangent("IN.positionWS") + ";"); break;
                case 4: c.line(o + " = meAbsoluteWorld(IN.positionWS);"); break;  // World is relative to the render origin
                default: c.line(o + " = IN.positionWS;"); break;
            }
        };
        d.keywords = {"world position", "object position", "vertex position"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.bindposition", "Bind Pose Position", "Input/Geometry",
                         "Where the vertex is on the mesh before skinning (animated models): textures and patterns placed with it "
                         "stick to the skin instead of sliding when the model moves. Static meshes: the same as Position.");
        d.options = {choice("Space", {"Object", "World"}, 0)};
        d.outputs = {out("Out", V3)};
        d.emit = [](EmitContext& c) {
            const std::string o = c.output(0);
            if (c.choice("Space") == 1) c.line(o + " = meObjectToWorld(IN.instance, IN.bindPositionOS);");
            else c.line(o + " = IN.bindPositionOS;");
        };
        d.keywords = {"rest pose", "skinning", "unskinned position", "reference position", "animation"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.bindnormal", "Bind Pose Normal", "Input/Geometry",
                         "The surface normal before skinning (animated models), e.g. for triplanar mapping that must not slide "
                         "when the model moves. Static meshes: the same as Normal Vector.");
        d.options = {choice("Space", {"Object", "World"}, 0)};
        d.outputs = {out("Out", V3)};
        d.emit = [](EmitContext& c) {
            const std::string o = c.output(0);
            if (c.choice("Space") == 1) c.line(o + " = meObjectToWorldNormal(IN.instance, IN.bindNormalOS);");
            else c.line(o + " = IN.bindNormalOS;");
        };
        d.keywords = {"rest pose", "skinning", "unskinned normal", "animation"};
        lib.add(d);
    }
    struct VectorInput {
        const char* id;
        const char* name;
        const char* os;
        const char* ws;
        const char* ts;
        const char* description;
    };
    for (const VectorInput& vi : {VectorInput{"input.normal", "Normal Vector", "IN.normalOS", "IN.normalWS", "float3(0, 0, 1)", "The surface normal."},
                                  VectorInput{"input.tangent", "Tangent Vector", "IN.tangentOS", "IN.tangentWS", "float3(1, 0, 0)",
                                              "The surface tangent (from UV derivatives in the fragment stage)."},
                                  VectorInput{"input.bitangent", "Bitangent Vector", "IN.bitangentOS", "IN.bitangentWS", "float3(0, 1, 0)",
                                              "The surface bitangent."}}) {
        NodeDef d = node(vi.id, vi.name, "Input/Geometry", vi.description);
        d.options = {choice("Space", {"Object", "World", "View", "Tangent"}, 1)};
        d.outputs = {out("Out", V3)};
        const std::string os = vi.os, ws = vi.ws, ts = vi.ts;
        d.emit = [os, ws, ts](EmitContext& c) {
            const std::string o = c.output(0);
            switch (c.choice("Space")) {
                case 0: c.line(o + " = " + os + ";"); break;
                case 2: c.line(o + " = normalize(meWorldToViewDir(" + ws + "));"); break;
                case 3: c.line(o + " = " + ts + ";"); break;
                default: c.line(o + " = " + ws + ";"); break;
            }
        };
        lib.add(d);
    }
    for (int normalized = 1; normalized >= 0; --normalized) {
        NodeDef d = normalized ? node("input.viewdir", "View Direction", "Input/Geometry", "Direction from the surface towards the camera (normalized).")
                               : node("input.viewvector", "View Vector", "Input/Geometry", "Vector from the surface to the camera (not normalized).");
        d.options = {choice("Space", {"Object", "World", "View", "Tangent"}, 1)};
        d.outputs = {out("Out", V3)};
        const std::string w = normalized ? "IN.viewDirWS" : "IN.viewVectorWS";
        d.emit = [w, normalized](EmitContext& c) {
            const std::string o = c.output(0);
            std::string e;
            switch (c.choice("Space")) {
                case 0: e = "meWorldToObjectDir(IN.instance, " + w + ")"; break;
                case 2: e = "meWorldToViewDir(" + w + ")"; break;
                case 3: e = toTangent(w); break;
                default: e = w; break;
            }
            c.line(o + " = " + (normalized && c.choice("Space") == 0 ? "normalize(" + e + ")" : e) + ";");
        };
        lib.add(d);
    }
    {
        NodeDef d = node("input.uv", "UV", "Input/Geometry", "Texture coordinates of the mesh.");
        d.outputs = {out("Out", V4)};
        d.code = "$o0 = IN.uv0;";
        d.keywords = {"texcoord", "uv0"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.vertexcolor", "Vertex Color", "Input/Geometry", "The mesh's vertex color (linear). Model colors are baked into it on import.");
        d.outputs = {out("Out", V4)};
        d.code = "$o0 = IN.vertexColor;";
        lib.add(d);
    }
    {
        NodeDef d = node("input.screenpos", "Screen Position", "Input/Geometry",
                         "Where the pixel is on screen. Default: 0..1 from the bottom left. Raw: clip space. Center: -1..1. Tiled: "
                         "repeats keeping the aspect. Pixel: pixel coordinates from the top left.");
        d.options = {choice("Mode", {"Default", "Raw", "Center", "Tiled", "Pixel"})};
        d.outputs = {out("Out", V4)};
        d.emit = [](EmitContext& c) {
            const std::string o = c.output(0);
            switch (c.choice("Mode")) {
                case 1: c.line(o + " = IN.clipPos;"); break;
                case 2: c.line(o + " = float4(IN.screenPos.xy * 2.0 - 1.0, 0, 0);"); break;
                case 3:
                    c.line(o + " = float4(frac(float2((IN.screenPos.x * 2.0 - 1.0) * meFrame.cameraParams.w, IN.screenPos.y * 2.0 - 1.0)), 0, 0);");
                    break;
                case 4: c.line(o + " = float4(IN.pixelPos.xy, 0, 0);"); break;
                default: c.line(o + " = float4(IN.screenPos.xy, 0, 0);"); break;
            }
        };
        lib.add(d);
    }
    {
        NodeDef d = node("input.instanceid", "Instance ID", "Input/Geometry", "Index of the drawn instance in this frame.");
        d.outputs = {out("Out", F)};
        d.code = "$o0 = (float)IN.instanceId;";
        lib.add(d);
    }
    {
        NodeDef d = node("input.vertexid", "Vertex ID", "Input/Geometry", "Index of the vertex (vertex stage only).");
        d.outputs = {out("Out", F)};
        d.code = "$o0 = (float)IN.vertexId;";
        d.stage = StageRule::VertexOnly;
        lib.add(d);
    }
    {
        NodeDef d = node("input.frontface", "Is Front Face", "Input/Geometry", "True for the front side of a triangle (two-sided materials).");
        d.outputs = {out("Out", B)};
        d.code = "$o0 = IN.frontFace;";
        d.stage = StageRule::FragmentOnly;
        lib.add(d);
    }

    // ------------------------------------------------------------------ Input/Scene (engine values)
    {
        NodeDef d = node("input.object", "Object", "Input/Scene", "The drawn entity: its Transform and the tint of its Model component.");
        d.outputs = {out("Position", V3), out("Scale", V3), out("Rotation", V3), out("Tint", V4)};
        d.code = "$o0 = IN.instance.position;\n$o1 = IN.instance.scale;\n$o2 = float3(IN.instance.yaw, IN.instance.pitch, IN.instance.roll);\n$o3 = IN.instance.tint;";
        d.keywords = {"entity", "transform", "tint"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.camera", "Camera", "Input/Scene", "The camera this frame is rendered from.");
        d.outputs = {out("Position", V3), out("Direction", V3), out("Orthographic", F), out("Near Plane", F), out("Far Plane", F),
                     out("Field Of View", F), out("Aspect", F)};
        d.code =
            "$o0 = meFrame.cameraPos.xyz;\n$o1 = meFrame.cameraDir.xyz;\n$o2 = meFrame.cameraPos.w;\n$o3 = meFrame.cameraParams.x;\n"
            "$o4 = meFrame.cameraParams.y;\n$o5 = meFrame.cameraDir.w;\n$o6 = meFrame.cameraParams.w;";
        lib.add(d);
    }
    {
        NodeDef d = node("input.mainlight", "Main Light", "Input/Scene",
                         "The scene's sun (the first entity with a DirectionalLight). Direction points towards the light.");
        d.outputs = {out("Direction", V3), out("Color", V3), out("Intensity", F), out("Shadow", F)};
        d.code = "$o0 = meMainLightDirection();\n$o1 = meMainLightColor();\n$o2 = meFrame.sunDir.w;\n"
                 "$o3 = meMainLightShadow(IN.positionWS, IN.normalWS);";
        d.keywords = {"sun", "directional light", "light direction", "shadow"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.ambient", "Ambient", "Input/Scene", "The scene's ambient light (AmbientLight component): its color for a normal and the gradient colors.");
        d.inputs = {inBound("Normal", V3, Binding::NormalWS)};
        d.outputs = {out("Color", V3), out("Sky", V3), out("Equator", V3), out("Ground", V3)};
        d.code = "$o0 = meBaseIrradiance(meBaseLightOf(IN), IN.positionWS, normalize($i0));\n$o1 = meFrame.ambientSky.rgb;\n$o2 = meFrame.ambientEquator.rgb;\n$o3 = meFrame.ambientGround.rgb;";
        d.keywords = {"sky", "environment"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.indirectlight", "Indirect Light", "Input/Scene",
                         "Diffuse light arriving from the surroundings for a normal (what albedo is multiplied by): screen-space global "
                         "illumination when the map has it (light bounced off what is on screen, with its ambient occlusion), else the "
                         "sky's / AmbientLight's ambient light x ambient occlusion. Transparent materials and particles get the light of the "
                         "surfaces around them, more coarsely. Visibility: 0..1 (1 without SSGI).");
        d.inputs = {inBound("Position", V3, Binding::PositionWS), inBound("Normal", V3, Binding::NormalWS)};
        d.outputs = {out("Color", V3), out("Visibility", F)};
        d.code = "$o0 = meIndirectDiffuseVisibility(meBaseLightOf(IN), $i0, normalize($i1), $o1);\n$o1 = $o1 < 0.0 ? 1.0 : $o1;";
        d.keywords = {"global illumination", "gi", "ssgi", "bounce", "ambient occlusion", "swiatlo posrednie"};
        lib.add(d);
    }
    // ---- full-screen passes (Full Screen material type, renderer features). In other graphs and in
    // node previews there is no image: they show a placeholder.
    {
        NodeDef d = node("input.blitsource", "Blit Source", "Input/Full Screen",
                         "The image a Full Screen Pass works on (what was rendered so far), linear color. Only in Full Screen graphs.");
        d.inputs = {inBound("UV", V2, Binding::UV0)};
        d.outputs = {out("RGBA", V4), out("RGB", V3), out("A", F)};
        d.emit = [](EmitContext& c) {
            const std::string uv = c.input(0);
            c.line("#if ME_FULLSCREEN");
            c.line(c.output(0) + " = meSampleBlitSource(" + uv + ".xy);");
            c.line("#else");
            c.line(c.output(0) + " = float4(" + uv + ".xy, 0.5, 1.0);  // no image outside full-screen passes");
            c.line("#endif");
            c.line(c.output(1) + " = " + c.output(0) + ".rgb;");
            c.line(c.output(2) + " = " + c.output(0) + ".a;");
        };
        d.keywords = {"screen color", "scene color", "source", "camera color", "post process"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.scenedepth", "Scene Depth", "Input/Full Screen",
                         "The camera depth under the pixel. Raw: as stored, 1 near and 0 far or nothing there; Eye: distance from the camera plane in meters; "
                         "World Position: where that surface is. Only in Full Screen graphs.");
        d.options = {choice("Mode", {"Eye", "Raw", "Linear 01"})};
        d.inputs = {inBound("UV", V2, Binding::UV0)};
        d.outputs = {out("Depth", F), out("World Position", V3)};
        d.emit = [](EmitContext& c) {
            const std::string uv = c.input(0);
            const std::string raw = c.output(0) + "_raw";
            c.line("#if ME_FULLSCREEN");
            c.line("float " + raw + " = meSampleSceneDepth(" + uv + ".xy);");
            c.line("#else");
            c.line("float " + raw + " = 1.0;");
            c.line("#endif");
            switch (c.choice("Mode")) {
                case 1: c.line(c.output(0) + " = " + raw + ";"); break;
                case 2: c.line(c.output(0) + " = saturate(meLinearEyeDepth(" + raw + ") * meFrame.cameraParams.z);"); break;
                default: c.line(c.output(0) + " = meLinearEyeDepth(" + raw + ");"); break;
            }
            c.line("#if ME_FULLSCREEN");
            c.line(c.output(1) + " = meWorldPositionFromDepth(" + uv + ".xy, " + raw + ");");
            c.line("#else");
            c.line(c.output(1) + " = IN.positionWS;");
            c.line("#endif");
        };
        d.keywords = {"depth", "z buffer", "fog", "linear depth"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.screen", "Screen", "Input/Scene", "Size of the render target in pixels.");
        d.outputs = {out("Width", F), out("Height", F), out("Texel Size", V2)};
        d.code = "$o0 = meFrame.screen.x;\n$o1 = meFrame.screen.y;\n$o2 = meFrame.screen.zw;";
        lib.add(d);
    }
    {
        NodeDef d = node("input.matrix", "Transformation Matrix", "Input/Scene", "Engine matrices: model (object -> world), view, projection and their inverses.");
        d.options = {choice("Matrix", {"Model", "Inverse Model", "View", "Inverse View", "Projection", "Inverse Projection", "View Projection",
                                       "Inverse View Projection"})};
        d.outputs = {out("Out", M4)};
        d.emit = [](EmitContext& c) {
            static const char* m[] = {"meModelMatrix(IN.instance)", "meInverseModelMatrix(IN.instance)", "meViewMatrix()", "meInvViewMatrix()",
                                      "meProjMatrix()", "meInvProjMatrix()", "meViewProjMatrix()", "meInvViewProjMatrix()"};
            c.line(c.output(0) + " = " + m[std::clamp(c.choice("Matrix"), 0, 7)] + ";");
        };
        d.keywords = {"mvp", "model matrix", "view matrix", "projection"};
        lib.add(d);
    }
    {
        NodeDef d = node("input.objecttoclip", "Object To Clip", "Input/Scene",
                         "Helper: an object-space position through model, view and projection (what the engine does to every vertex).");
        d.inputs = {inBound("Position", V3, Binding::PositionOS)};
        d.outputs = {out("Clip", V4), out("World", V3), out("View", V3), out("Screen", V2)};
        d.code =
            "$o1 = meObjectToWorld(IN.instance, $i0);\n$o2 = meWorldToView($o1);\n$o0 = meWorldToClip($o1);\n"
            "$o3 = float2(($o0.x / $o0.w) * 0.5 + 0.5, 0.5 - ($o0.y / $o0.w) * 0.5);";
        d.keywords = {"mvp", "clip space", "project"};
        lib.add(d);
    }

    // ------------------------------------------------------------------ properties (blackboard)
    {
        NodeDef d = node("property", "Property", "Properties", "A value set per material (blackboard).");
        d.hidden = true;
        d.options = {OptionDef{"Property", {}, 0, "", false}};
        d.ports = [](const Node& n, const Graph* g, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            ins.clear();
            PortType t = F;
            auto it = n.texts.find("Property");
            if (g && it != n.texts.end())
                if (const Property* p = g->findProperty(it->second)) {
                    switch (p->type) {
                        case ShaderPropertyType::Vector2: t = V2; break;
                        case ShaderPropertyType::Vector3: t = V3; break;
                        case ShaderPropertyType::Vector4:
                        case ShaderPropertyType::Color: t = V4; break;
                        case ShaderPropertyType::Bool: t = B; break;
                        case ShaderPropertyType::Texture2D: t = TEX; break;
                        default: t = F; break;
                    }
                }
            outs = {out("Out", t)};
        };
        d.emit = [](EmitContext& c) {
            const std::string id = c.text("Property");
            const int index = c.propertyIndex(id);
            const Property* p = c.graph().findProperty(id);
            if (index < 0 || !p) {
                c.error("the property of this node was deleted");
                return;
            }
            const std::string v = "meMaterial.p[" + std::to_string(index) + "]";
            switch (p->type) {
                case ShaderPropertyType::Texture2D: c.setTextureOutput(0, index); break;
                case ShaderPropertyType::Vector2: c.line(c.output(0) + " = " + v + ".xy;"); break;
                case ShaderPropertyType::Vector3: c.line(c.output(0) + " = " + v + ".xyz;"); break;
                case ShaderPropertyType::Vector4:
                case ShaderPropertyType::Color: c.line(c.output(0) + " = " + v + ";"); break;
                case ShaderPropertyType::Bool: c.line(c.output(0) + " = " + v + ".x != 0.0;"); break;
                default: c.line(c.output(0) + " = " + v + ".x;"); break;
            }
        };
        lib.add(d);
    }

    // ------------------------------------------------------------------ Input/Texture
    {
        NodeDef d = node("texture.sample", "Sample Texture 2D", "Input/Texture",
                         "Reads a texture at a UV. Type Normal unpacks a normal map (connect to Normal). Pick a texture on the node or "
                         "connect a texture property.");
        d.inputs = {in("Texture", TEX), inBound("UV", V2, Binding::UV0)};
        d.outputs = {out("RGBA", V4), out("R", F), out("G", F), out("B", F), out("A", F), out("Normal", V3)};
        d.options = {choice("Type", {"Default", "Normal"}), choice("Default", {"White", "Black", "Gray", "Normal"}),
                     choice("Filter", {"Point", "Linear", "Trilinear"}, 2), choice("Wrap", {"Repeat", "Clamp", "Mirror"})};
        d.emit = [](EmitContext& c) {
            const Link* from = c.graph().linkTo(c.node().id, 1);
            const Node* relief = from && from->fromPort == 0 ? c.graph().find(from->fromNode) : nullptr;
            std::string sample = c.vertexStage() ? c.texture(0) + ".SampleLevel(" + c.input(1) + ", 0)" : c.texture(0) + ".Sample(" + c.input(1) + ")";
            if (!c.vertexStage() && relief && relief->type == kReliefNode)  // its UV jumps between pixels: the slopes of the surface's own
                sample = c.texture(0) + ".SampleGrad(" + c.input(1) + ", " + c.input(1) + "_dx, " + c.input(1) + "_dy)";
            c.line(c.output(0) + " = " + sample + ";");
            if (c.choice("Type") == 1) {
                c.line(c.output(5) + " = meNormalUnpack(" + c.output(0) + ");");
                c.line(c.output(0) + " = float4(" + c.output(5) + ", 1.0);");
            } else {
                c.line(c.output(5) + " = meNormalUnpack(" + c.output(0) + ");");
            }
            c.line(c.output(1) + " = " + c.output(0) + ".r;\n" + c.output(2) + " = " + c.output(0) + ".g;\n" + c.output(3) + " = " + c.output(0) +
                   ".b;\n" + c.output(4) + " = " + c.output(0) + ".a;");
        };
        d.keywords = {"texture", "image", "albedo", "normal map"};
        lib.add(d);
    }
    {
        NodeDef d = node("texture.samplelod", "Sample Texture 2D LOD", "Input/Texture", "Reads a texture at a chosen mip level (works in the vertex stage too).");
        d.inputs = {in("Texture", TEX), inBound("UV", V2, Binding::UV0), in("LOD", F)};
        d.outputs = {out("RGBA", V4), out("R", F), out("G", F), out("B", F), out("A", F)};
        d.options = {choice("Default", {"White", "Black", "Gray", "Normal"}), choice("Filter", {"Point", "Linear", "Trilinear"}, 2),
                     choice("Wrap", {"Repeat", "Clamp", "Mirror"})};
        d.code = "$o0 = $tex0.SampleLevel($i1, $i2);\n$o1 = $o0.r;\n$o2 = $o0.g;\n$o3 = $o0.b;\n$o4 = $o0.a;";
        lib.add(d);
    }
    {
        NodeDef d = node("texture.asset", "Texture 2D Asset", "Input/Texture", "A texture picked on the node, to feed several Sample nodes.");
        d.inputs = {in("Texture", TEX)};
        d.outputs = {out("Out", TEX)};
        d.options = {choice("Default", {"White", "Black", "Gray", "Normal"}), choice("Filter", {"Point", "Linear", "Trilinear"}, 2),
                     choice("Wrap", {"Repeat", "Clamp", "Mirror"})};
        d.emit = [](EmitContext& c) { c.setTextureOutput(0, c.textureInput(0)); };
        lib.add(d);
    }
    {
        NodeDef d = node("texture.texelsize", "Texel Size", "Input/Texture", "Size of a texture in pixels and of one pixel in UV.");
        d.inputs = {in("Texture", TEX)};
        d.outputs = {out("Width", F), out("Height", F), out("Texel", V2)};
        d.code = "$o0 = $texel0.z;\n$o1 = $texel0.w;\n$o2 = $texel0.xy;";
        lib.add(d);
    }
    {
        NodeDef d = node("texture.triplanar", "Triplanar", "Input/Texture",
                         "Projects a texture from three sides (no UVs needed: terrain, rocks). Type Normal returns a world-space normal "
                         "(set the master's normal space to World).");
        d.inputs = {in("Texture", TEX), inBound("Position", V3, Binding::PositionWS), inBound("Normal", V3, Binding::NormalWS),
                    in("Tile", F, {1, 0, 0, 0}), in("Blend", F, {1, 0, 0, 0})};
        d.outputs = {out("Out", V4)};
        d.options = {choice("Type", {"Default", "Normal"}), choice("Default", {"White", "Black", "Gray", "Normal"}),
                     choice("Filter", {"Point", "Linear", "Trilinear"}, 2), choice("Wrap", {"Repeat", "Clamp", "Mirror"})};
        d.emit = [](EmitContext& c) {
            const std::string args = c.texture(0) + ", " + c.input(1) + ", normalize(" + c.input(2) + "), " + c.input(3) + ", " + c.input(4);
            if (c.choice("Type") == 1) {
                if (c.vertexStage()) c.error("Triplanar normals work only in the fragment stage");
                else c.line(c.output(0) + " = float4(meTriplanarNormal(" + args + "), 1.0);");
            } else {
                c.line(c.output(0) + " = " + (c.vertexStage() ? "meTriplanarLod(" : "meTriplanar(") + args + ");");
            }
        };
        d.keywords = {"world projection", "terrain"};
        lib.add(d);
    }
}

}  // namespace me::shadergraph

// The VFX Graph's contexts, blocks and operators (see VfxNodes.h for what code can use).
#include "VfxNodes.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <utility>

#include <nlohmann/json.hpp>

#include "CodeGen.h"
#include "VfxCodeGen.h"

namespace me::vfxgraph {

using namespace shadergraph;

namespace {

const PortType F = PortType::Float, V2 = PortType::Vec2, V3 = PortType::Vec3, V4 = PortType::Vec4, B = PortType::Bool, TEX = PortType::Texture2D,
               FLOW = PortType::Flow, DYN = PortType::Dynamic;

std::map<std::string, uint8_t>& blockTable() {
    static std::map<std::string, uint8_t> t;
    return t;
}

NodeDef def(const std::string& id, const std::string& name, const std::string& category, const std::string& description) {
    NodeDef d;
    d.id = id;
    d.name = name;
    d.category = category;
    d.description = description;
    return d;
}

OptionDef text(const std::string& name, const std::string& value) {
    OptionDef o;
    o.name = name;
    o.defaultText = value;
    return o;
}

PortDef colorIn(const std::string& name, std::array<float, 4> v, PortType t = PortType::Vec3) {
    PortDef p = in(name, t, v);
    p.color = true;
    return p;
}

void replaceAll(std::string& s, const std::string& what, const std::string& with) {
    for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + with.size())) s.replace(at, what.size(), with);
}

// A template with $ID (the node's id: random salts), then the shader graph placeholders.
std::function<void(EmitContext&)> code(std::string text) {
    return [text](EmitContext& c) {
        std::string s = text;
        replaceAll(s, "$ID", std::to_string(c.node().id) + "u");
        c.line(c.expand(s));
    };
}

std::string id(const EmitContext& c, int add = 0) { return std::to_string(c.node().id * 16 + static_cast<uint32_t>(add)) + "u"; }

const char* randomOf(PortType t) {
    switch (t) {
        case PortType::Vec2: return "vfxRandom2";
        case PortType::Vec3: return "vfxRandom3";
        case PortType::Vec4: return "vfxRandom4";
        default: return "vfxRandom";
    }
}

std::vector<std::string> attributeLabels(bool writable) {
    std::vector<std::string> out;
    for (const Attribute& a : attributes())
        if (!writable || !a.readOnly) out.push_back(a.label);
    return out;
}
const Attribute& attributeAt(int index, bool writable) {
    int i = 0;
    for (const Attribute& a : attributes()) {
        if (writable && a.readOnly) continue;
        if (i++ == index) return a;
    }
    return attributes()[0];
}

PortDef attributeValue(const Attribute& a, const std::string& name) {
    PortDef p = in(name, a.type, {a.value[0], a.value[1], a.value[2], a.value[3]});
    p.color = a.color;
    return p;
}

// The particle's world position (operators' default "Position" input).
const char* kWorldPosition = "vfxSimToWorld(P.position)";
// Where noise is read: at a position from the graph, or at the particle.
std::string noisePosition(EmitContext& c) { return c.connected(0) ? c.input(0) : "vfxNoisePosition(" + std::string(kWorldPosition) + ")"; }
// An input that is a position in the world: a graph gives the world's own coordinates, the particles
// count from the effect's anchor (me_vfx.slang).
std::string worldInput(EmitContext& c, int input) { return "vfxFromAbsolute(" + c.input(input) + ")"; }
bool isPosition(const Attribute& a) { return std::string_view(a.name) == "position" || std::string_view(a.name) == "targetPosition"; }
const char* kAge01 = "saturate(P.age / max(P.lifetime, 1e-5))";

void addBlock(NodeLibrary& lib, NodeDef d, uint8_t contexts) {
    d.hidden = true;
    blockTable()[d.id] = contexts;
    lib.addBuiltin(std::move(d));
}

// ------------------------------------------------------------------------------------ contexts

void registerContexts(NodeLibrary& lib) {
    auto context = [&](NodeDef d) {
        d.hidden = true;
        lib.addBuiltin(std::move(d));
    };
    {
        NodeDef d = def("vfx.ctx.event", "Event", "Context",
                        "A named event: \"OnPlay\" when the effect starts, \"OnStop\" when it stops, or one of your own sent from C# "
                        "(VisualEffects.SendEvent). Link it to a Spawn context's Start / Stop, or straight to Initialize to spawn Count "
                        "particles at the event's position.");
        d.outputs = {out("Flow", FLOW)};
        d.options = {text("Name", "OnPlay"), text("Count", "1")};
        context(d);
    }
    {
        NodeDef d = def("vfx.ctx.spawn", "Spawn", "Context",
                        "How many particles to spawn and when (the CPU decides, the GPU only gets a count). Starts with \"OnPlay\" "
                        "(or the events linked to Start), stops with \"OnStop\" (or Stop). Loop Duration 0 = forever.");
        d.inputs = {in("Start", FLOW), in("Stop", FLOW)};
        d.outputs = {out("Flow", FLOW)};
        d.options = {text("Loop Duration", "0"), text("Loop Count", "0"), text("Delay", "0")};
        context(d);
    }
    {
        NodeDef d = def("vfx.ctx.init", "Initialize Particle", "Context",
                        "One particle system: new particles get their attributes here (once). Capacity: the most particles alive at once. "
                        "Local space: particles move with the effect; World: they stay where they were spawned (trails, smoke). Bounds "
                        "(local): the box the particles stay in (culling, sorting). LOD Distance (m, 0: off): farther from the camera "
                        "it spawns fewer particles, none at twice the distance (the quality level scales it).");
        d.inputs = {in("Flow", FLOW)};
        d.outputs = {out("Flow", FLOW)};
        d.options = {text("Name", "System"), text("Capacity", "1024"), choice("Space", {"Local", "World"}), text("Bounds Center", "0 1 0"),
                     text("Bounds Size", "4 4 4"), text("LOD Distance", "0")};
        context(d);
    }
    {
        NodeDef d = def("vfx.ctx.update", "Update Particle", "Context",
                        "Every frame, for every living particle: forces, collisions, life. Then the particle moves by its velocity, ages, "
                        "and dies when its age passes its lifetime (each step can be switched off).");
        d.inputs = {in("Flow", FLOW)};
        d.outputs = {out("Flow", FLOW)};
        d.options = {choice("Integrate Position", {"On", "Off"}), choice("Integrate Rotation", {"On", "Off"}), choice("Age Particles", {"On", "Off"}),
                     choice("Reap Particles", {"On", "Off"})};
        context(d);
    }
    auto surfacePorts = [](bool texture) {
        std::vector<PortDef> p = {in("Flow", FLOW)};
        if (texture) p.push_back(in("Main Texture", TEX));
        PortDef base = inBound("Base Color", V3, Binding::TintedColor);
        p.push_back(base);
        p.push_back(inBound("Alpha", F, Binding::TintedAlpha));
        p.push_back(colorIn("Emission", {0, 0, 0, 0}));
        p.push_back(in("Normal (Tangent Space)", V3, {0, 0, 1, 0}));
        p.push_back(in("Metallic", F, {0, 0, 0, 0}));
        p.push_back(in("Smoothness", F, {0.5f, 0, 0, 0}));
        p.push_back(in("Alpha Clip Threshold", F, {0.5f, 0, 0, 0}));
        return p;
    };
    {
        NodeDef d = def("vfx.ctx.quad", "Output Particle Quad", "Context",
                        "Draws every particle as a quad (camera facing by default), textured, lit or unlit. Additive and Alpha blend "
                        "with what is behind (sorted with the transparent objects; Sort: back to front inside the system too); Opaque "
                        "and Alpha Clip draw with the opaque objects. Soft Particles: meters over which they fade into the scene.");
        d.inputs = surfacePorts(true);
        d.options = {choice("Blend", {"Additive", "Alpha", "Premultiplied", "Opaque", "Alpha Clip"}),
                     choice("Lighting", {"Unlit", "Lit"}),
                     choice("Orientation", {"Face Camera Plane", "Face Camera Position", "Along Velocity", "Horizontal", "Vertical", "Fixed (Angle)"}),
                     choice("Shape", {"Auto", "Quad", "Soft Circle", "Circle"}),
                     choice("Sort", {"Auto", "On", "Off"}),
                     text("Soft Particles", "0.25"),
                     text("Stretch", "0.05"),
                     text("Flipbook", "0 0"),
                     choice("Flipbook Blend", {"Off", "On"}),
                     text("Queue", "0")};
        context(d);
    }
    {
        NodeDef d = def("vfx.ctx.mesh", "Output Particle Mesh", "Context",
                        "Draws a mesh (a model asset) for every particle, turned by its Angle (degrees) and sized by Size x Scale: "
                        "debris, leaves, coins. Opaque by default (with the opaque objects); opaque and alpha-clipped meshes cast "
                        "shadows from the main light (Cast Shadows).");
        d.inputs = surfacePorts(true);
        d.options = {text("Mesh", ""), choice("Blend", {"Opaque", "Alpha Clip", "Alpha", "Additive", "Premultiplied"}), choice("Lighting", {"Lit", "Unlit"}),
                     choice("Sort", {"Auto", "On", "Off"}), text("Soft Particles", "0"), text("Queue", "0"),
                     choice("Cast Shadows", {"On", "Off"})};
        context(d);
    }
    {
        NodeDef d = def("vfx.ctx.strip", "Output Particle Strip", "Context",
                        "A ribbon through every particle's last positions: trails of projectiles, sword swings, comets, magic. "
                        "Points: how many positions each particle remembers (2-64), one every Sample Interval seconds (0: every "
                        "frame); Trail Time cuts points older than that (s, 0: all). Width x the particle's Size; Taper and Fade make "
                        "the end narrower / more transparent (0..1). The trail stays in world space even in a local-space system.");
        d.inputs = {in("Flow", FLOW), in("Main Texture", TEX), inBound("Base Color", V3, Binding::TintedColor), inBound("Alpha", F, Binding::TintedAlpha),
                    colorIn("Emission", {0, 0, 0, 0}), in("Width", F, {1, 0, 0, 0})};
        d.options = {choice("Blend", {"Additive", "Alpha", "Premultiplied"}),
                     text("Points", "24"),
                     text("Sample Interval", "0.02"),
                     text("Trail Time", "0"),
                     text("Taper", "1"),
                     text("Fade", "1"),
                     choice("Texture", {"Along the Trail", "Per Segment"}),
                     text("Queue", "0")};
        d.keywords = {"trail", "ribbon", "strip", "smear", "swoosh"};
        context(d);
    }
    {
        NodeDef d = def("vfx.ctx.light", "Output Particle Light", "Context",
                        "Every particle is a point light (lumens, like a Point Light) that lights everything through the clustered "
                        "renderer: meshes, water, other particles. No shadows. At most 4096 particle lights per frame.");
        d.inputs = {in("Flow", FLOW), inBound("Color", V3, Binding::TintedColor), in("Intensity (lm)", F, {200, 0, 0, 0}), in("Range", F, {3, 0, 0, 0})};
        d.options = {choice("Multiply by Alpha", {"On", "Off"})};
        context(d);
    }
}

// ------------------------------------------------------------------------------------ blocks

void registerSpawnBlocks(NodeLibrary& lib) {
    const uint8_t s = kSpawnBlock;
    {
        NodeDef d = def("vfx.spawn.rate", "Constant Spawn Rate", "Block/Spawn", "Particles per second, steadily.");
        d.inputs = {in("Rate", F, {16, 0, 0, 0})};
        addBlock(lib, d, s);
    }
    {
        NodeDef d = def("vfx.spawn.burst", "Single Burst", "Block/Spawn", "Count particles at once, Delay seconds into each loop.");
        d.inputs = {in("Count", F, {50, 0, 0, 0}), in("Delay", F, {0, 0, 0, 0})};
        addBlock(lib, d, s);
    }
    {
        NodeDef d = def("vfx.spawn.periodic", "Periodic Burst", "Block/Spawn", "Count particles every Period seconds, the first after Delay.");
        d.inputs = {in("Count", F, {10, 0, 0, 0}), in("Delay", F, {0, 0, 0, 0}), in("Period", F, {0.5f, 0, 0, 0})};
        addBlock(lib, d, s);
    }
    {
        NodeDef d = def("vfx.spawn.variable", "Variable Spawn Rate", "Block/Spawn", "A rate between Min and Max, picked anew every Period seconds (flickering fire).");
        d.inputs = {in("Min", F, {5, 0, 0, 0}), in("Max", F, {30, 0, 0, 0}), in("Period", F, {0.2f, 0, 0, 0})};
        addBlock(lib, d, s);
    }
    {
        NodeDef d = def("vfx.spawn.distance", "Spawn over Distance", "Block/Spawn", "Particles per meter the effect moves (trails behind a moving entity).");
        d.inputs = {in("Per Meter", F, {10, 0, 0, 0})};
        addBlock(lib, d, s);
    }
}

void registerAttributeBlocks(NodeLibrary& lib) {
    const uint8_t all = kInitBlock | kUpdateBlock | kOutputBlock;
    {
        NodeDef d = def("vfx.set", "Set Attribute", "Block/Attribute",
                        "Sets an attribute of the particle: to a value, or to a random value between A and B (Uniform: one random number "
                        "for every component, Per Component: one each). Composition: Set, Add, Multiply or Blend with what it was.");
        d.options = {choice("Attribute", attributeLabels(true), 1), choice("Composition", {"Set", "Add", "Multiply", "Blend"}),
                     choice("Random", {"Off", "Uniform", "Per Component"})};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            auto get = [&](const char* name) {
                auto it = n.choices.find(name);
                return it == n.choices.end() ? (std::string(name) == "Attribute" ? 1 : 0) : it->second;
            };
            const Attribute& a = attributeAt(get("Attribute"), true);
            ins.clear();
            outs.clear();
            if (get("Random") == 0) {
                ins.push_back(attributeValue(a, a.label));
            } else {
                ins.push_back(attributeValue(a, "A"));
                ins.push_back(attributeValue(a, "B"));
            }
            if (get("Composition") == 3) ins.push_back(in("Blend", F, {0.5f, 0, 0, 0}));
        };
        d.emit = [](EmitContext& c) {
            const Attribute& a = attributeAt(c.choice("Attribute"), true);
            const int random = c.choice("Random");
            const std::string T = typeName(a.type);
            std::string v;
            int next = 1;
            if (random == 0) {
                v = c.input(0);
            } else {
                const std::string r = random == 1 ? "(" + T + ")(vfxRandom(SEED, " + id(c) + "))"
                                                  : std::string(randomOf(a.type)) + "(SEED, " + id(c) + ")";
                v = "lerp(" + c.input(0) + ", " + c.input(1) + ", " + r + ")";
                next = 2;
            }
            const std::string target = std::string("P.") + a.name;
            if (isPosition(a)) {  // (Add moves it by an offset: the same in every space)
                const std::string was = "vfxSimToGraph(" + target + ")";
                switch (c.choice("Composition")) {
                    case 1: c.line(target + " += " + v + ";"); break;
                    case 2: c.line(target + " = vfxGraphToSim(" + was + " * " + v + ");"); break;
                    case 3: c.line(target + " = lerp(" + target + ", vfxGraphToSim(" + v + "), saturate(" + c.input(next) + "));"); break;
                    default: c.line(target + " = vfxGraphToSim(" + v + ");"); break;
                }
                return;
            }
            switch (c.choice("Composition")) {
                case 1: c.line(target + " += " + v + ";"); break;
                case 2: c.line(target + " *= " + v + ";"); break;
                case 3: c.line(target + " = lerp(" + target + ", " + v + ", saturate(" + c.input(next) + "));"); break;
                default: c.line(target + " = " + v + ";"); break;
            }
        };
        d.keywords = {"velocity", "color", "size", "lifetime", "random", "set", "position", "angle", "mass"};
        addBlock(lib, d, all);
    }
    {
        NodeDef d = def("vfx.custom.set", "Set Custom Attribute", "Block/Attribute",
                        "An attribute of your own (stored with the particle; read it with Get Custom Attribute).");
        d.options = {text("Name", "custom"), choice("Type", {"Float", "Vector 2", "Vector 3", "Vector 4"}), choice("Composition", {"Set", "Add", "Multiply"})};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            auto it = n.choices.find("Type");
            const int t = it == n.choices.end() ? 0 : it->second;
            ins = {in("Value", vectorOf(t + 1))};
            outs.clear();
        };
        d.emit = [](EmitContext& c) {
            const std::string target = "P.custom_" + customAttributeName(c.text("Name"));
            const int comp = c.choice("Composition");
            c.line(target + (comp == 1 ? " += " : comp == 2 ? " *= " : " = ") + c.input(0) + ";");
        };
        addBlock(lib, d, all);
    }
    {
        NodeDef d = def("vfx.init.lifetime", "Set Lifetime Random", "Block/Attribute", "Seconds the particle lives: between Min and Max.");
        d.inputs = {in("Min", F, {1, 0, 0, 0}), in("Max", F, {2, 0, 0, 0})};
        d.emit = code("P.lifetime = lerp($i0, $i1, vfxRandom(SEED, $ID));");
        addBlock(lib, d, kInitBlock);
    }
    {
        NodeDef d = def("vfx.init.color", "Set Color", "Block/Attribute", "The particle's color and alpha (HDR: brighter than 1 glows with bloom).");
        d.inputs = {colorIn("Color", {1, 1, 1, 1}), in("Alpha", F, {1, 0, 0, 0}), in("Intensity", F, {1, 0, 0, 0})};
        d.emit = code("P.color = $i0 * $i2;\nP.alpha = $i1;");
        addBlock(lib, d, all);
    }
    {
        NodeDef d = def("vfx.init.colorrandom", "Set Color Random", "Block/Attribute", "A color between two (one random blend per particle).");
        d.inputs = {colorIn("A", {1, 0.45f, 0.1f, 1}), colorIn("B", {1, 0.9f, 0.4f, 1}), in("Intensity", F, {1, 0, 0, 0})};
        d.emit = code("P.color = lerp($i0, $i1, vfxRandom(SEED, $ID)) * $i2;");
        addBlock(lib, d, all);
    }
    {
        NodeDef d = def("vfx.init.size", "Set Size Random", "Block/Attribute", "The particle's size in meters (quads: width and height).");
        d.inputs = {in("Min", F, {0.05f, 0, 0, 0}), in("Max", F, {0.15f, 0, 0, 0})};
        d.emit = code("P.size = lerp($i0, $i1, vfxRandom(SEED, $ID));");
        addBlock(lib, d, all);
    }
    {
        NodeDef d = def("vfx.init.angle", "Set Angle Random", "Block/Attribute",
                        "A random turn (degrees) and optionally spin (degrees per second); quads turn around their facing axis (Z).");
        d.inputs = {in("Angle Range", F, {360, 0, 0, 0}), in("Spin Min", F, {0, 0, 0, 0}), in("Spin Max", F, {0, 0, 0, 0})};
        d.emit = code("P.angle.z = (vfxRandom(SEED, $ID) - 0.5) * $i0;\nP.angularVelocity.z = lerp($i1, $i2, vfxRandom(SEED, $ID + 1u));");
        addBlock(lib, d, kInitBlock | kUpdateBlock);
    }
    {
        NodeDef d = def("vfx.init.velocity", "Set Velocity Random", "Block/Velocity", "A velocity between Min and Max (per component, m/s; effect's axes).");
        d.inputs = {in("Min", V3, {-1, 1, -1, 0}), in("Max", V3, {1, 3, 1, 0})};
        d.emit = code("P.velocity = vfxLocalDirToSim(lerp($i0, $i1, vfxRandom3(SEED, $ID)));");
        addBlock(lib, d, kInitBlock | kUpdateBlock);
    }
    {
        NodeDef d = def("vfx.vel.direction", "Velocity from Direction & Speed", "Block/Velocity",
                        "Speed (random between Min and Max) along a direction (effect's axes), randomly spread in a cone of Spread degrees.");
        d.inputs = {in("Direction", V3, {0, 1, 0, 0}), in("Spread", F, {25, 0, 0, 0}), in("Speed Min", F, {2, 0, 0, 0}), in("Speed Max", F, {4, 0, 0, 0})};
        d.options = {choice("Composition", {"Set", "Add"})};
        d.emit = [](EmitContext& c) {
            const std::string n = "v" + std::to_string(c.node().id);
            c.line("float3 " + n + "_d = normalize(" + c.input(0) + " + 1e-9);");
            c.line("float3 " + n + "_t, " + n + "_b;");
            c.line("vfxBasis(" + n + "_d, " + n + "_t, " + n + "_b);");
            c.line("float2 " + n + "_r = vfxRandom2(SEED, " + id(c) + ");");
            c.line("float " + n + "_c = lerp(1.0, cos(radians(clamp(" + c.input(1) + ", 0.0, 180.0))), " + n + "_r.x);");
            c.line("float " + n + "_s = sqrt(max(1.0 - " + n + "_c * " + n + "_c, 0.0));");
            c.line("float " + n + "_a = " + n + "_r.y * 6.28318530718;");
            c.line("float3 " + n + "_v = (" + n + "_d * " + n + "_c + (" + n + "_t * cos(" + n + "_a) + " + n + "_b * sin(" + n + "_a)) * " + n + "_s) * lerp(" +
                   c.input(2) + ", " + c.input(3) + ", vfxRandom(SEED, " + id(c, 1) + "));");
            c.line(std::string("P.velocity ") + (c.choice("Composition") == 1 ? "+= " : "= ") + "vfxLocalDirToSim(" + n + "_v);");
        };
        addBlock(lib, d, kInitBlock | kUpdateBlock);
    }
}

void registerShapeBlocks(NodeLibrary& lib) {
    const uint8_t where = kInitBlock | kUpdateBlock;
    // Every shape: a point in the effect's space (P.position), and a velocity away from the
    // shape's center / along its axis of Speed m/s (0: leaves the velocity alone).
    auto finish = [](EmitContext& c, const std::string& p, const std::string& dir, int speedInput) {
        c.line("P.position = vfxLocalToSim(" + p + ");");
        c.line("P.velocity += vfxLocalDirToSim(" + dir + ") * " + c.input(speedInput) + ";");
    };
    {
        NodeDef d = def("vfx.pos.sphere", "Position: Sphere", "Block/Position",
                        "A random point in a sphere: Thickness 1 = anywhere inside, 0 = on its surface. Arc: degrees of it used (around Y).");
        d.inputs = {in("Center", V3), in("Radius", F, {0.5f, 0, 0, 0}), in("Thickness", F, {1, 0, 0, 0}), in("Arc", F, {360, 0, 0, 0}),
                    in("Speed (outwards)", F, {0, 0, 0, 0})};
        d.emit = [finish](EmitContext& c) {
            const std::string n = "s" + std::to_string(c.node().id);
            c.line("float3 " + n + "_r = vfxRandom3(SEED, " + id(c) + ");");
            c.line("float " + n + "_z = " + n + "_r.x * 2.0 - 1.0;");
            c.line("float " + n + "_a = " + n + "_r.y * radians(clamp(" + c.input(3) + ", 0.0, 360.0));");
            c.line("float3 " + n + "_d = float3(sqrt(max(1.0 - " + n + "_z * " + n + "_z, 0.0)) * cos(" + n + "_a), " + n + "_z, sqrt(max(1.0 - " + n + "_z * " + n +
                   "_z, 0.0)) * sin(" + n + "_a));");
            c.line("float " + n + "_t = saturate(" + c.input(2) + ");");
            c.line("float " + n + "_k = pow(lerp(pow(1.0 - " + n + "_t, 3.0), 1.0, " + n + "_r.z), 1.0 / 3.0) * " + c.input(1) + ";");
            finish(c, c.input(0) + " + " + n + "_d * " + n + "_k", n + "_d", 4);
        };
        d.keywords = {"spawn", "emitter", "ball"};
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.pos.box", "Position: Box", "Block/Position", "A random point in a box (Surface: on its faces).");
        d.inputs = {in("Center", V3), in("Size", V3, {1, 1, 1, 0}), in("Speed (outwards)", F, {0, 0, 0, 0})};
        d.options = {choice("Mode", {"Volume", "Surface"})};
        d.emit = [finish](EmitContext& c) {
            const std::string n = "b" + std::to_string(c.node().id);
            c.line("float3 " + n + "_r = vfxRandom3(SEED, " + id(c) + ") - 0.5;");
            if (c.choice("Mode") == 1) {
                // a face, weighted by its area, then the point pushed onto it
                c.line("float3 " + n + "_s = " + c.input(1) + ";");
                c.line("float3 " + n + "_w = float3(" + n + "_s.y * " + n + "_s.z, " + n + "_s.x * " + n + "_s.z, " + n + "_s.x * " + n + "_s.y);");
                c.line("float " + n + "_f = vfxRandom(SEED, " + id(c, 1) + ") * (" + n + "_w.x + " + n + "_w.y + " + n + "_w.z);");
                c.line("float " + n + "_sg = vfxRandom(SEED, " + id(c, 2) + ") < 0.5 ? -0.5 : 0.5;");
                c.line("if (" + n + "_f < " + n + "_w.x) " + n + "_r.x = " + n + "_sg; else if (" + n + "_f < " + n + "_w.x + " + n + "_w.y) " + n + "_r.y = " + n +
                       "_sg; else " + n + "_r.z = " + n + "_sg;");
            }
            finish(c, c.input(0) + " + " + n + "_r * " + c.input(1), "normalize(" + n + "_r + 1e-9)", 2);
        };
        d.keywords = {"cube", "area"};
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.pos.cone", "Position: Cone", "Block/Position",
                        "A random point in a cone along +Y (Base Radius at the bottom, Top Radius at Height); the velocity follows the cone's "
                        "sides. Mode Base: only on the bottom disc (a fountain, a jet).");
        d.inputs = {in("Base Radius", F, {0.2f, 0, 0, 0}), in("Top Radius", F, {0.6f, 0, 0, 0}), in("Height", F, {1, 0, 0, 0}), in("Arc", F, {360, 0, 0, 0}),
                    in("Speed (along)", F, {3, 0, 0, 0})};
        d.options = {choice("Mode", {"Base", "Volume"})};
        d.emit = [finish](EmitContext& c) {
            const std::string n = "c" + std::to_string(c.node().id);
            c.line("float3 " + n + "_r = vfxRandom3(SEED, " + id(c) + ");");
            c.line("float " + n + "_a = " + n + "_r.x * radians(clamp(" + c.input(3) + ", 0.0, 360.0));");
            c.line("float " + n + "_u = sqrt(" + n + "_r.y);");
            c.line("float " + n + "_h = " + (c.choice("Mode") == 1 ? n + "_r.z" : std::string("0.0")) + ";");
            c.line("float2 " + n + "_ring = float2(cos(" + n + "_a), sin(" + n + "_a));");
            c.line("float " + n + "_rad = lerp(" + c.input(0) + ", " + c.input(1) + ", " + n + "_h) * " + n + "_u;");
            c.line("float3 " + n + "_p = float3(" + n + "_ring.x * " + n + "_rad, " + n + "_h * " + c.input(2) + ", " + n + "_ring.y * " + n + "_rad);");
            c.line("float3 " + n + "_side = float3(" + n + "_ring.x * (" + c.input(1) + " - " + c.input(0) + ") * " + n + "_u, " + c.input(2) + ", " + n + "_ring.y * (" +
                   c.input(1) + " - " + c.input(0) + ") * " + n + "_u);");
            finish(c, n + "_p", "normalize(" + n + "_side + 1e-9)", 4);
        };
        d.keywords = {"fountain", "jet", "spray"};
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.pos.circle", "Position: Circle", "Block/Position",
                        "A random point on a circle in the XZ plane (Thickness 1: anywhere inside the disc); the velocity points outwards.");
        d.inputs = {in("Center", V3), in("Radius", F, {1, 0, 0, 0}), in("Thickness", F, {0, 0, 0, 0}), in("Arc", F, {360, 0, 0, 0}),
                    in("Speed (outwards)", F, {0, 0, 0, 0})};
        d.emit = [finish](EmitContext& c) {
            const std::string n = "r" + std::to_string(c.node().id);
            c.line("float2 " + n + "_r = vfxRandom2(SEED, " + id(c) + ");");
            c.line("float " + n + "_a = " + n + "_r.x * radians(clamp(" + c.input(3) + ", 0.0, 360.0));");
            c.line("float3 " + n + "_d = float3(cos(" + n + "_a), 0, sin(" + n + "_a));");
            c.line("float " + n + "_k = sqrt(lerp(pow(1.0 - saturate(" + c.input(2) + "), 2.0), 1.0, " + n + "_r.y)) * " + c.input(1) + ";");
            finish(c, c.input(0) + " + " + n + "_d * " + n + "_k", n + "_d", 4);
        };
        d.keywords = {"ring", "disc"};
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.pos.line", "Position: Line", "Block/Position", "A random point between Start and End.");
        d.inputs = {in("Start", V3, {-1, 0, 0, 0}), in("End", V3, {1, 0, 0, 0})};
        d.emit = code("P.position = vfxLocalToSim(lerp($i0, $i1, vfxRandom(SEED, $ID)));");
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.pos.torus", "Position: Torus", "Block/Position", "A random point in a torus around Y (a ring of smoke, a portal).");
        d.inputs = {in("Center", V3), in("Major Radius", F, {1, 0, 0, 0}), in("Minor Radius", F, {0.2f, 0, 0, 0}), in("Speed (outwards)", F, {0, 0, 0, 0})};
        d.emit = [finish](EmitContext& c) {
            const std::string n = "t" + std::to_string(c.node().id);
            c.line("float3 " + n + "_r = vfxRandom3(SEED, " + id(c) + ");");
            c.line("float " + n + "_a = " + n + "_r.x * 6.28318530718, " + n + "_b = " + n + "_r.y * 6.28318530718;");
            c.line("float3 " + n + "_ring = float3(cos(" + n + "_a), 0, sin(" + n + "_a));");
            c.line("float3 " + n + "_d = " + n + "_ring * cos(" + n + "_b) + float3(0, sin(" + n + "_b), 0);");
            finish(c, c.input(0) + " + " + n + "_ring * " + c.input(1) + " + " + n + "_d * " + c.input(2) + " * sqrt(" + n + "_r.z)", n + "_d", 3);
        };
        d.keywords = {"donut", "ring", "portal"};
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.pos.sequential", "Position: Sequential", "Block/Position",
                        "Places particles in order instead of randomly (by spawn index): along a line, around a circle or on a grid. Count: "
                        "how many make the whole shape before it repeats (grid: X x Y x Z).");
        d.options = {choice("Shape", {"Line", "Circle", "Grid"})};
        d.inputs = {in("Start / Center", V3, {0, 0, 0, 0}), in("End / Size", V3, {2, 0, 0, 0}), in("Count", V3, {16, 1, 1, 0})};
        d.emit = [](EmitContext& c) {
            const std::string n = "q" + std::to_string(c.node().id);
            c.line("float " + n + "_i = float(VFX_SPAWN_INDEX);");
            c.line("float3 " + n + "_n = max(floor(" + c.input(2) + "), 1.0);");
            switch (c.choice("Shape")) {
                case 1:
                    c.line("float " + n + "_a = fmod(" + n + "_i, " + n + "_n.x) / " + n + "_n.x * 6.28318530718;");
                    c.line("P.position = vfxLocalToSim(" + c.input(0) + " + float3(cos(" + n + "_a), 0, sin(" + n + "_a)) * " + c.input(1) + ".x);");
                    break;
                case 2:
                    c.line("float3 " + n + "_g = float3(fmod(" + n + "_i, " + n + "_n.x), fmod(floor(" + n + "_i / " + n + "_n.x), " + n + "_n.y), fmod(floor(" + n +
                           "_i / (" + n + "_n.x * " + n + "_n.y)), " + n + "_n.z));");
                    c.line("P.position = vfxLocalToSim(" + c.input(0) + " + ((" + n + "_g + 0.5) / " + n + "_n - 0.5) * " + c.input(1) + ");");
                    break;
                default:
                    c.line("P.position = vfxLocalToSim(lerp(" + c.input(0) + ", " + c.input(1) + ", fmod(" + n + "_i, " + n + "_n.x) / max(" + n + "_n.x - 1.0, 1.0)));");
                    break;
            }
        };
        d.keywords = {"grid", "order", "ring", "array"};
        addBlock(lib, d, kInitBlock);
    }
    {
        NodeDef d = def("vfx.pos.mesh", "Position: Mesh", "Block/Position",
                        "A random point on a mesh's surface (and its normal): a model asset, or This Entity's Model - the model of the "
                        "entity playing the effect, animated (skinned) ones as they move this frame: auras, burning, dissolving "
                        "characters. Offset pushes the point out along the normal (m), Speed gives it velocity along it. Triangles are "
                        "picked evenly (denser where the mesh has more of them).");
        d.inputs = {in("Offset (along normal)", F, {0, 0, 0, 0}), in("Speed (along normal)", F, {0, 0, 0, 0})};
        d.options = {choice("Source", {"Mesh Asset", "This Entity's Model"}), text("Mesh", "")};
        d.emit = [](EmitContext& c) {
            const std::string n = "m" + std::to_string(c.node().id);
            c.line("float3 " + n + "_n;");
            c.line("float3 " + n + "_p = vfxSampleMesh(SEED, " + id(c) + ", " + n + "_n);");
            c.line("P.position = vfxWorldToSim(" + n + "_p + " + n + "_n * " + c.input(0) + ");");
            c.line("P.velocity += vfxWorldDirToSim(" + n + "_n) * " + c.input(1) + ";");
        };
        d.keywords = {"surface", "skinned", "character", "model", "aura", "emit from mesh", "vertices"};
        addBlock(lib, d, kInitBlock);
    }
}

void registerForceBlocks(NodeLibrary& lib) {
    const uint8_t u = kUpdateBlock;
    {
        NodeDef d = def("vfx.force.gravity", "Gravity", "Block/Forces", "Accelerates particles (world space, m/s²).");
        d.inputs = {in("Gravity", V3, {0, -9.81f, 0, 0})};
        d.emit = code("P.velocity += vfxWorldDirToSim($i0) * dt;");
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.force.add", "Force", "Block/Forces", "A constant force (Newton: divided by the particle's mass). Space: World or the effect's axes.");
        d.inputs = {in("Force", V3, {0, 2, 0, 0})};
        d.options = {choice("Space", {"World", "Local"})};
        d.emit = [](EmitContext& c) {
            const std::string f = c.choice("Space") == 1 ? "vfxLocalDirToSim(" + c.input(0) + ")" : "vfxWorldDirToSim(" + c.input(0) + ")";
            c.line("P.velocity += " + f + " * dt / max(P.mass, 1e-4);");
        };
        d.keywords = {"wind", "push", "buoyancy"};
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.force.drag", "Linear Drag", "Block/Forces", "Slows particles down (air resistance); with Use Size bigger ones slow down more.");
        d.inputs = {in("Drag", F, {0.5f, 0, 0, 0})};
        d.options = {choice("Use Size", {"Off", "On"})};
        d.emit = [](EmitContext& c) {
            const std::string k = c.choice("Use Size") == 1 ? " * max(P.size * P.size * 100.0, 1e-4)" : "";
            c.line("P.velocity *= exp(-max(" + c.input(0) + ", 0.0)" + k + " * dt / max(P.mass, 1e-4));");
        };
        d.keywords = {"damping", "friction", "air"};
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.force.turbulence", "Turbulence", "Block/Forces",
                        "Swirling motion from 3D curl noise (no sinks: particles never clump). Relative: velocity pulled towards the flow "
                        "(Drag: how fast); Additive: the flow accelerates them. Scroll moves the noise through space over time.");
        d.inputs = {in("Intensity", F, {1, 0, 0, 0}), in("Frequency", F, {0.8f, 0, 0, 0}), in("Octaves", F, {2, 0, 0, 0}), in("Roughness", F, {0.5f, 0, 0, 0}),
                    in("Lacunarity", F, {2, 0, 0, 0}), in("Drag", F, {1.5f, 0, 0, 0}), in("Scroll", V3, {0, 0.3f, 0, 0})};
        d.options = {choice("Mode", {"Relative", "Additive"})};
        d.emit = [](EmitContext& c) {
            const std::string n = "u" + std::to_string(c.node().id);
            c.line("float3 " + n + "_p = vfxNoisePosition(vfxSimToWorld(P.position)) * " + c.input(1) + " - " + c.input(6) + " * vfxTotalTime();");
            c.line("float3 " + n + "_f = vfxWorldDirToSim(vfxCurlNoise(" + n + "_p, int(clamp(" + c.input(2) + ", 1.0, 8.0)), " + c.input(3) + ", " + c.input(4) + ")) * " +
                   c.input(0) + ";");
            if (c.choice("Mode") == 1) c.line("P.velocity += " + n + "_f * dt / max(P.mass, 1e-4);");
            else c.line("P.velocity += (" + n + "_f - P.velocity) * saturate(" + c.input(5) + " * dt / max(P.mass, 1e-4));");
        };
        d.keywords = {"noise", "curl", "swirl", "wind", "chaos"};
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.force.vortex", "Vortex", "Block/Forces",
                        "Spins particles around an axis through Center (world space): Speed m/s around it, Pull m/s² towards it "
                        "(negative: away). Tornadoes, whirlpools, magic circles.");
        d.inputs = {in("Center", V3), in("Axis", V3, {0, 1, 0, 0}), in("Speed", F, {3, 0, 0, 0}), in("Pull", F, {1, 0, 0, 0}), in("Lift", F, {0, 0, 0, 0})};
        d.options = {choice("Space", {"Local", "World"})};
        d.emit = [](EmitContext& c) {
            const std::string n = "x" + std::to_string(c.node().id);
            const bool world = c.choice("Space") == 1;
            c.line("float3 " + n + "_c = " + (world ? worldInput(c, 0) : "vfxLocalToWorld(" + c.input(0) + ")") + ";");
            c.line("float3 " + n + "_ax = normalize(" + (world ? c.input(1) : "vfxLocalToWorldDir(" + c.input(1) + ")") + " + 1e-9);");
            c.line("float3 " + n + "_rel = vfxSimToWorld(P.position) - " + n + "_c;");
            c.line("float3 " + n + "_rad = " + n + "_rel - " + n + "_ax * dot(" + n + "_rel, " + n + "_ax);");
            c.line("float3 " + n + "_tan = normalize(cross(" + n + "_ax, " + n + "_rad) + 1e-9);");
            c.line("float3 " + n + "_v = vfxSimDirToWorld(P.velocity);");
            c.line("float3 " + n + "_spin = " + n + "_tan * " + c.input(2) + ";");
            c.line(n + "_v += (" + n + "_spin - " + n + "_tan * dot(" + n + "_v, " + n + "_tan)) * saturate(4.0 * dt);");
            c.line(n + "_v += (-normalize(" + n + "_rad + 1e-9) * " + c.input(3) + " + " + n + "_ax * " + c.input(4) + ") * dt;");
            c.line("P.velocity = vfxWorldDirToSim(" + n + "_v);");
        };
        d.keywords = {"tornado", "whirlpool", "spin", "orbit", "swirl"};
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.force.attractor", "Attractor", "Block/Forces",
                        "Pulls particles towards a point (negative Strength: pushes away) within Radius; Falloff weakens it with distance.");
        d.inputs = {in("Position", V3, {0, 1, 0, 0}), in("Strength", F, {5, 0, 0, 0}), in("Radius", F, {5, 0, 0, 0})};
        d.options = {choice("Space", {"Local", "World"}), choice("Falloff", {"None", "Linear", "Inverse Square"})};
        d.emit = [](EmitContext& c) {
            const std::string n = "a" + std::to_string(c.node().id);
            const bool world = c.choice("Space") == 1;
            c.line("float3 " + n + "_d = " + (world ? worldInput(c, 0) : "vfxLocalToWorld(" + c.input(0) + ")") + " - vfxSimToWorld(P.position);");
            c.line("float " + n + "_l = length(" + n + "_d);");
            const int falloff = c.choice("Falloff");
            const std::string w = falloff == 1 ? "saturate(1.0 - " + n + "_l / max(" + c.input(2) + ", 1e-4))"
                                  : falloff == 2 ? "1.0 / max(" + n + "_l * " + n + "_l, 0.04)"
                                                 : "1.0";
            c.line("if (" + n + "_l < " + c.input(2) + ") P.velocity += vfxWorldDirToSim(" + n + "_d / max(" + n + "_l, 1e-4)) * " + c.input(1) + " * " + w +
                   " * dt / max(P.mass, 1e-4);");
        };
        d.keywords = {"gravity well", "magnet", "black hole", "repel", "pull"};
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.force.conform", "Conform to Sphere", "Block/Forces",
                        "Draws particles onto the surface of a sphere and keeps them there (energy shields, orbs).");
        d.inputs = {in("Center", V3, {0, 1, 0, 0}), in("Radius", F, {1, 0, 0, 0}), in("Attraction", F, {10, 0, 0, 0}), in("Stickiness", F, {4, 0, 0, 0})};
        d.emit = [](EmitContext& c) {
            const std::string n = "g" + std::to_string(c.node().id);
            c.line("float3 " + n + "_d = vfxLocalToSim(" + c.input(0) + ") - P.position;");
            c.line("float " + n + "_l = max(length(" + n + "_d), 1e-4);");
            c.line("float3 " + n + "_n = " + n + "_d / " + n + "_l;");
            c.line("float " + n + "_gap = " + n + "_l - " + c.input(1) + ";");
            c.line("P.velocity += " + n + "_n * " + n + "_gap * " + c.input(2) + " * dt;");
            c.line("P.velocity -= " + n + "_n * dot(P.velocity, " + n + "_n) * saturate(" + c.input(3) + " * dt);");
        };
        d.keywords = {"shield", "orb", "surface"};
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.vel.limit", "Speed Limit", "Block/Forces", "Particles never go faster than Max Speed (m/s).");
        d.inputs = {in("Max Speed", F, {10, 0, 0, 0})};
        d.emit = code("{ float s = length(P.velocity); if (s > $i0) P.velocity *= $i0 / max(s, 1e-6); }");
        d.keywords = {"clamp", "max velocity"};
        addBlock(lib, d, u);
    }
}

void registerCollisionBlocks(NodeLibrary& lib) {
    const uint8_t u = kUpdateBlock;
    // the velocity after hitting a surface with normal n (world space): bounce, friction, energy loss
    auto bounce = [](EmitContext& c, const std::string& n, const std::string& normal, int bounceIn, int frictionIn, int lossIn) {
        c.line("float3 " + n + "_v = vfxSimDirToWorld(P.velocity);");
        c.line("float " + n + "_vn = dot(" + n + "_v, " + normal + ");");
        c.line("if (" + n + "_vn < 0.0) " + n + "_v = (" + n + "_v - " + normal + " * " + n + "_vn) * (1.0 - saturate(" + c.input(frictionIn) + ")) - " + normal + " * " + n +
               "_vn * " + c.input(bounceIn) + ";");
        c.line("P.velocity = vfxWorldDirToSim(" + n + "_v);");
        c.line("P.age += saturate(" + c.input(lossIn) + ") * P.lifetime;");
        c.line("collided = 1.0;");
    };
    auto common = [](std::vector<PortDef> shape) {
        shape.push_back(in("Bounce", F, {0.4f, 0, 0, 0}));
        shape.push_back(in("Friction", F, {0.1f, 0, 0, 0}));
        shape.push_back(in("Lifetime Loss", F, {0, 0, 0, 0}));
        shape.push_back(in("Radius", F, {0.05f, 0, 0, 0}));
        return shape;
    };
    {
        NodeDef d = def("vfx.col.plane", "Collide with Plane", "Block/Collision",
                        "An infinite plane particles bounce off (world space, through Point, facing Normal): the ground. Lifetime Loss: "
                        "part of the lifetime lost per hit.");
        d.inputs = common({in("Point", V3), in("Normal", V3, {0, 1, 0, 0})});
        d.emit = [bounce](EmitContext& c) {
            const std::string n = "p" + std::to_string(c.node().id);
            c.line("float3 " + n + "_n = normalize(" + c.input(1) + " + 1e-9);");
            c.line("float3 " + n + "_w = vfxSimToWorld(P.position);");
            c.line("float " + n + "_d = dot(" + n + "_w - " + worldInput(c, 0) + ", " + n + "_n) - " + c.input(5) + ";");
            c.line("if (" + n + "_d < 0.0)");
            c.line("{");
            c.line("    P.position = vfxWorldToSim(" + n + "_w - " + n + "_n * " + n + "_d);");
            bounce(c, n, n + "_n", 2, 3, 4);
            c.line("}");
        };
        d.keywords = {"ground", "floor", "bounce"};
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.col.sphere", "Collide with Sphere", "Block/Collision", "A sphere particles bounce off (Inside: they stay in it). World space.");
        d.inputs = common({in("Center", V3), in("Sphere Radius", F, {1, 0, 0, 0})});
        d.options = {choice("Mode", {"Solid", "Inside"})};
        d.emit = [bounce](EmitContext& c) {
            const std::string n = "o" + std::to_string(c.node().id);
            const bool inside = c.choice("Mode") == 1;
            c.line("float3 " + n + "_w = vfxSimToWorld(P.position);");
            c.line("float3 " + n + "_r = " + n + "_w - " + worldInput(c, 0) + ";");
            c.line("float " + n + "_l = max(length(" + n + "_r), 1e-5);");
            c.line("float3 " + n + "_n = " + n + "_r / " + n + "_l" + (inside ? " * -1.0" : "") + ";");
            c.line("float " + n + "_d = " + (inside ? c.input(1) + " - " + n + "_l" : n + "_l - " + c.input(1)) + " - " + c.input(5) + ";");
            c.line("if (" + n + "_d < 0.0)");
            c.line("{");
            c.line("    P.position = vfxWorldToSim(" + n + "_w - " + n + "_n * " + n + "_d);");
            bounce(c, n, n + "_n", 2, 3, 4);
            c.line("}");
        };
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.col.box", "Collide with Box", "Block/Collision", "A box particles bounce off (Inside: they stay in it). World space.");
        d.inputs = common({in("Center", V3), in("Size", V3, {2, 2, 2, 0})});
        d.options = {choice("Mode", {"Solid", "Inside"})};
        d.emit = [bounce](EmitContext& c) {
            const std::string n = "k" + std::to_string(c.node().id);
            const bool inside = c.choice("Mode") == 1;
            c.line("float3 " + n + "_w = vfxSimToWorld(P.position);");
            c.line("float3 " + n + "_l = " + n + "_w - " + worldInput(c, 0) + ";");
            c.line("float3 " + n + "_h = " + c.input(1) + " * 0.5;");
            c.line("float " + n + "_sd = vfxSdBox(" + n + "_l, " + n + "_h);");
            c.line("float3 " + n + "_n = vfxSdBoxNormal(" + n + "_l, " + n + "_h)" + (inside ? " * -1.0" : "") + ";");
            c.line("float " + n + "_d = " + (inside ? "-" + n + "_sd" : n + "_sd") + " - " + c.input(5) + ";");
            c.line("if (" + n + "_d < 0.0)");
            c.line("{");
            c.line("    P.position = vfxWorldToSim(" + n + "_w - " + n + "_n * " + n + "_d);");
            bounce(c, n, n + "_n", 2, 3, 4);
            c.line("}");
        };
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.col.depth", "Collide with Depth Buffer", "Block/Collision",
                        "Particles bounce off whatever the camera sees (last frame's depth): the whole scene without colliders. Only "
                        "where it is on screen; Thickness: how deep behind a surface still counts as inside it.");
        d.inputs = {in("Bounce", F, {0.3f, 0, 0, 0}), in("Friction", F, {0.2f, 0, 0, 0}), in("Lifetime Loss", F, {0, 0, 0, 0}), in("Radius", F, {0.03f, 0, 0, 0}),
                    in("Thickness", F, {0.5f, 0, 0, 0})};
        d.emit = [bounce](EmitContext& c) {
            const std::string n = "z" + std::to_string(c.node().id);
            c.line("float2 " + n + "_uv; float " + n + "_d;");
            c.line("float3 " + n + "_w = vfxSimToWorld(P.position);");
            c.line("if (vfxSceneDepthAt(" + n + "_w, " + n + "_uv, " + n + "_d) && " + n + "_d < " + c.input(3) + " && " + n + "_d > -" + c.input(4) + ")");
            c.line("{");
            c.line("    float3 " + n + "_n = vfxSceneNormalAt(" + n + "_uv);");
            c.line("    P.position = vfxWorldToSim(" + n + "_w + " + n + "_n * (" + c.input(3) + " - " + n + "_d));");
            bounce(c, n, n + "_n", 0, 1, 2);
            c.line("}");
        };
        d.keywords = {"scene", "screen space", "ground", "world"};
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.kill.shape", "Kill (Shape)", "Block/Collision", "Particles die inside (or outside) a sphere or a box (world space).");
        d.inputs = {in("Center", V3), in("Size / Radius", V3, {1, 1, 1, 0})};
        d.options = {choice("Shape", {"Sphere", "Box"}), choice("Kill", {"Inside", "Outside"})};
        d.emit = [](EmitContext& c) {
            const std::string n = "d" + std::to_string(c.node().id);
            c.line("float3 " + n + "_l = vfxSimToWorld(P.position) - " + worldInput(c, 0) + ";");
            c.line(std::string("bool ") + n + "_in = " +
                   (c.choice("Shape") == 1 ? "all(abs(" + n + "_l) <= " + c.input(1) + " * 0.5)" : "length(" + n + "_l) <= " + c.input(1) + ".x") + ";");
            c.line(std::string("if (") + (c.choice("Kill") == 1 ? "!" : "") + n + "_in) alive = false;");
        };
        addBlock(lib, d, u);
    }
    {
        NodeDef d = def("vfx.kill.when", "Kill (Condition)", "Block/Collision", "The particle dies when Condition is true.");
        d.inputs = {in("Condition", B)};
        d.emit = code("if ($i0) alive = false;");
        addBlock(lib, d, u);
    }
}

void registerLifeBlocks(NodeLibrary& lib) {
    const uint8_t where = kUpdateBlock | kOutputBlock;
    auto curveOptions = [](const std::string& curve) {
        return std::vector<OptionDef>{choice("Composition", {"Set", "Multiply"}), text("Curve", curve)};
    };
    auto curveCall = [](EmitContext& c) {
        const std::string fn = "vfxCurve" + std::to_string(c.node().id);
        c.global(fn, curveFunction(fn, parseCurve(c.text("Curve"))));
        return fn + "(" + kAge01 + ")";
    };
    {
        NodeDef d = def("vfx.life.size", "Size over Life", "Block/Life",
                        "Size from a curve over the particle's life (0 = born, 1 = dies) times Size. In an output it only changes how it is "
                        "drawn; Multiply there scales the particle's own size.");
        d.inputs = {in("Size", F, {0.2f, 0, 0, 0})};
        d.options = curveOptions("0:0, 0.15:1, 1:0.6");
        d.emit = [curveCall](EmitContext& c) {
            const std::string v = curveCall(c) + " * " + c.input(0);
            c.line(c.choice("Composition") == 1 ? "P.size *= " + v + ";" : "P.size = " + v + ";");
        };
        d.keywords = {"scale", "grow", "shrink", "curve"};
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.life.alpha", "Alpha over Life", "Block/Life", "Alpha from a curve over the particle's life (fade in and out).");
        d.inputs = {in("Alpha", F, {1, 0, 0, 0})};
        d.options = curveOptions("0:0, 0.1:1, 0.7:1, 1:0");
        d.emit = [curveCall](EmitContext& c) {
            const std::string v = curveCall(c) + " * " + c.input(0);
            c.line(c.choice("Composition") == 1 ? "P.alpha *= " + v + ";" : "P.alpha = " + v + ";");
        };
        d.keywords = {"fade", "opacity", "curve"};
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.life.color", "Color over Life", "Block/Life",
                        "Color (and alpha) from a gradient over the particle's life: sparks from white to orange to dark, smoke from grey "
                        "to transparent. Intensity multiplies the color (HDR glow).");
        d.inputs = {in("Intensity", F, {1, 0, 0, 0})};
        d.options = {choice("Composition", {"Set", "Multiply"}), text("Gradient", "0:1 1 1 1, 0.4:1 0.6 0.2 1, 1:0.3 0.05 0 0"),
                     choice("Channels", {"Color and Alpha", "Color", "Alpha"})};
        d.emit = [](EmitContext& c) {
            const std::string fn = "vfxGradient" + std::to_string(c.node().id);
            c.global(fn, gradientFunction(fn, parseGradient(c.text("Gradient"))));
            const std::string g = "g" + std::to_string(c.node().id);
            c.line("float4 " + g + " = " + fn + "(" + kAge01 + ");");
            const bool mul = c.choice("Composition") == 1;
            const int ch = c.choice("Channels");
            if (ch != 2) c.line(std::string("P.color ") + (mul ? "*= " : "= ") + g + ".rgb * " + c.input(0) + ";");
            if (ch != 1) c.line(std::string("P.alpha ") + (mul ? "*= " : "= ") + g + ".a;");
        };
        d.keywords = {"gradient", "fade", "tint"};
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.life.attribute", "Attribute over Life", "Block/Life", "Any attribute from a curve over life times Value (speed, mass, texture index, ...).");
        d.options = {choice("Attribute", attributeLabels(true), 6), choice("Composition", {"Set", "Multiply", "Add"}), text("Curve", "0:1, 1:0")};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            auto it = n.choices.find("Attribute");
            const Attribute& a = attributeAt(it == n.choices.end() ? 6 : it->second, true);
            ins = {attributeValue(a, "Value")};
            outs.clear();
        };
        d.emit = [curveCall](EmitContext& c) {
            const Attribute& a = attributeAt(c.choice("Attribute"), true);
            const std::string v = "(" + c.input(0) + " * " + curveCall(c) + ")";
            const int comp = c.choice("Composition");
            c.line(std::string("P.") + a.name + (comp == 1 ? " *= " : comp == 2 ? " += " : " = ") + v + ";");
        };
        addBlock(lib, d, where);
    }
    {
        NodeDef d = def("vfx.life.speed", "Speed over Life", "Block/Life",
                        "Scales how fast particles fly from a curve over their life (in Update: towards Speed x curve along their direction).");
        d.inputs = {in("Speed", F, {5, 0, 0, 0})};
        d.options = {text("Curve", "0:1, 1:0.1")};
        d.emit = [curveCall](EmitContext& c) {
            c.line("{ float s = length(P.velocity); if (s > 1e-6) P.velocity *= (" + c.input(0) + " * " + curveCall(c) + ") / s; }");
        };
        addBlock(lib, d, kUpdateBlock);
    }
    {
        NodeDef d = def("vfx.flipbook.play", "Flipbook Player", "Block/Life",
                        "Animates the texture index (an output's Flipbook): Loop at Frame Rate, Over Life (all frames once over the particle's "
                        "life), Once (at Frame Rate, then holds the last frame).");
        d.inputs = {in("Frame Rate", F, {24, 0, 0, 0}), in("Frames", F, {16, 0, 0, 0})};
        d.options = {choice("Mode", {"Loop", "Over Life", "Once"})};
        d.emit = [](EmitContext& c) {
            switch (c.choice("Mode")) {
                case 1: c.line("P.texIndex = " + std::string(kAge01) + " * max(" + c.input(1) + " - 0.001, 0.0);"); break;
                case 2: c.line("P.texIndex = min(P.age * " + c.input(0) + ", max(" + c.input(1) + " - 1.0, 0.0));"); break;
                default: c.line("P.texIndex = fmod(P.age * " + c.input(0) + ", max(" + c.input(1) + ", 1.0));"); break;
            }
        };
        d.keywords = {"sprite sheet", "animation", "atlas"};
        addBlock(lib, d, kUpdateBlock | kOutputBlock);
    }
}

void registerEventBlocks(NodeLibrary& lib) {
    // GPU events: link the block's Flow to the Initialize context of another system (sub-emitters).
    // The code generator writes their code (it knows which system they spawn into).
    auto trigger = [&](const std::string& id, const std::string& name, const std::string& description, std::vector<PortDef> inputs) {
        NodeDef d = def(id, name, "Block/GPU Events", description);
        d.inputs = std::move(inputs);
        d.outputs = {out("Spawn", FLOW)};
        d.keywords = {"sub emitter", "event", "trail", "spawn"};
        addBlock(lib, d, kUpdateBlock);
    };
    trigger("vfx.trigger.die", "Trigger Event on Die",
            "When the particle dies, Count particles spawn in the system linked to Spawn, inheriting its position, velocity, color and size "
            "(fireworks bursting, debris breaking up).",
            {in("Count", F, {20, 0, 0, 0})});
    trigger("vfx.trigger.rate", "Trigger Event Rate",
            "While the particle lives, Rate particles per second spawn in the linked system at its position: trails, smoke behind "
            "sparks.",
            {in("Rate", F, {20, 0, 0, 0})});
    trigger("vfx.trigger.always", "Trigger Event Always", "Every frame Count particles spawn in the linked system at the particle.",
            {in("Count", F, {1, 0, 0, 0})});
    trigger("vfx.trigger.collide", "Trigger Event on Collide", "When a collision block above hit something this frame: splashes, sparks on impact.",
            {in("Count", F, {5, 0, 0, 0})});
}

void registerOutputBlocks(NodeLibrary& lib) {
    const uint8_t o = kOutputBlock;
    {
        NodeDef d = def("vfx.out.size", "Multiply Size", "Block/Output", "Draws particles bigger or smaller (only the output changes).");
        d.inputs = {in("Size", F, {1, 0, 0, 0}), in("Scale", V3, {1, 1, 1, 0})};
        d.emit = code("P.size *= $i0;\nP.scale *= $i1;");
        addBlock(lib, d, o);
    }
    {
        NodeDef d = def("vfx.out.color", "Multiply Color", "Block/Output", "Tints and brightens what is drawn (Intensity > 1 glows with bloom).");
        d.inputs = {colorIn("Color", {1, 1, 1, 1}), in("Intensity", F, {1, 0, 0, 0}), in("Alpha", F, {1, 0, 0, 0})};
        d.emit = code("P.color *= $i0 * $i1;\nP.alpha *= $i2;");
        d.keywords = {"hdr", "glow", "emissive", "tint"};
        addBlock(lib, d, o);
    }
    {
        NodeDef d = def("vfx.out.camerafade", "Camera Fade", "Block/Output", "Fades particles close to the camera (fully gone at Near, fully there at Far, meters).");
        d.inputs = {in("Near", F, {0.3f, 0, 0, 0}), in("Far", F, {1.2f, 0, 0, 0})};
        d.emit = code("P.alpha *= saturate((length(vfxSimToWorld(P.position) - vfxCameraPosition()) - $i0) / max($i1 - $i0, 1e-4));");
        addBlock(lib, d, o);
    }
    {
        NodeDef d = def("vfx.out.pivot", "Set Pivot", "Block/Output", "Where the quad hangs from its particle (-0.5..0.5 per axis; 0 = the middle).");
        d.inputs = {in("Pivot", V3, {0, -0.5f, 0, 0})};
        d.emit = code("P.pivot = $i0;");
        addBlock(lib, d, o);
    }
    {
        NodeDef d = def("vfx.out.orient", "Orient to Velocity", "Block/Output", "Turns meshes / fixed quads to fly along their velocity (sets Angle).");
        d.emit = code("{ float3 v = normalize(P.velocity + 1e-9); P.angle = float3(degrees(-asin(clamp(v.y, -1.0, 1.0))), degrees(atan2(v.x, v.z)), P.angle.z); }");
        addBlock(lib, d, o);
    }
}

// ------------------------------------------------------------------------------------ operators

void registerOperators(NodeLibrary& lib) {
    auto add = [&](NodeDef d) { lib.addBuiltin(std::move(d)); };
    {
        NodeDef d = def("vfx.op.attribute", "Get Attribute", "VFX/Attributes", "An attribute of the particle (its value at this point of the context).");
        d.options = {choice("Attribute", attributeLabels(false), 0), choice("Space", {"Simulation", "World"})};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            auto it = n.choices.find("Attribute");
            const Attribute& a = attributeAt(it == n.choices.end() ? 0 : it->second, false);
            ins.clear();
            outs = {out(a.label, a.type)};
        };
        d.emit = [](EmitContext& c) {
            const Attribute& a = attributeAt(c.choice("Attribute"), false);
            std::string v = std::string("P.") + a.name;
            if (a.readOnly) v = "float(" + v + ")";
            if (isPosition(a)) {
                v = c.choice("Space") == 1 ? "vfxToAbsolute(vfxSimToWorld(" + v + "))" : "vfxSimToGraph(" + v + ")";
            } else if (c.choice("Space") == 1) {
                if (std::string(a.name) == "velocity") v = "vfxSimDirToWorld(" + v + ")";
            }
            c.line(c.output(0) + " = " + v + ";");
        };
        d.keywords = {"position", "velocity", "age", "lifetime", "color", "size", "particle"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.custom", "Get Custom Attribute", "VFX/Attributes", "An attribute of your own (Set Custom Attribute).");
        d.options = {text("Name", "custom"), choice("Type", {"Float", "Vector 2", "Vector 3", "Vector 4"})};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            auto it = n.choices.find("Type");
            ins.clear();
            outs = {out("Value", vectorOf((it == n.choices.end() ? 0 : it->second) + 1))};
        };
        d.emit = [](EmitContext& c) { c.line(c.output(0) + " = P.custom_" + customAttributeName(c.text("Name")) + ";"); };
        add(d);
    }
    {
        NodeDef d = def("vfx.op.age01", "Age over Lifetime", "VFX/Attributes", "0 when the particle is born, 1 when it dies.");
        d.outputs = {out("Age / Lifetime", F)};
        d.code = std::string("$o0 = ") + kAge01 + ";";
        d.keywords = {"normalized age", "life", "t"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.source", "Source Attribute", "VFX/Attributes",
                        "Initialize only: what the new particle comes from (an event from game code, or the particle of another system "
                        "that sent a GPU event), and its place in this frame's spawn.");
        d.options = {choice("Attribute", {"Position", "Velocity", "Color", "Alpha", "Size", "Age", "Lifetime", "Spawn Index", "Spawn Ratio", "From Event"})};
        d.ports = [](const Node& n, const Graph*, std::vector<PortDef>& ins, std::vector<PortDef>& outs) {
            auto it = n.choices.find("Attribute");
            const int a = it == n.choices.end() ? 0 : it->second;
            ins.clear();
            outs = {out("Out", a <= 1 ? V3 : a == 2 ? V3 : a == 9 ? B : F)};
        };
        d.emit = [](EmitContext& c) {
            static const char* exprs[] = {"S.position", "S.velocity", "S.color.rgb", "S.color.a", "S.size", "S.age", "S.lifetime", "float(S.spawnIndex)",
                                          "S.spawnRatio", "S.fromEvent"};
            const int a = std::clamp(c.choice("Attribute"), 0, 9);
            if (currentContext() != ContextKind::Initialize) {
                c.error("Source Attribute works only in an Initialize context");
                return;
            }
            c.line(c.output(0) + " = " + exprs[a] + ";");
        };
        d.keywords = {"event", "parent", "spawn index", "inherit"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.random", "Random Number", "VFX/Random",
                        "A random value between Min and Max. Constant: the same for the particle all its life; Every Frame: a new one "
                        "each frame. Per Component: each component its own.");
        d.inputs = {in("Min", DYN, {0, 0, 0, 0}), in("Max", DYN, {1, 1, 1, 1})};
        d.outputs = {out("Out", DYN)};
        d.options = {choice("Mode", {"Constant per Particle", "Every Frame"}), choice("Per Component", {"Off", "On"})};
        d.emit = [](EmitContext& c) {
            const std::string seed = c.choice("Mode") == 1 ? "SEED" : "P.seed";
            const PortType t = c.outputType(0);
            const std::string T = typeName(t);
            const std::string r = c.choice("Per Component") == 1 ? std::string(randomOf(t)) + "(" + seed + ", " + id(c) + ")"
                                                                  : "(" + T + ")(vfxRandom(" + seed + ", " + id(c) + "))";
            c.line(c.output(0) + " = lerp(" + c.input(0) + ", " + c.input(1) + ", " + r + ");");
        };
        d.keywords = {"rand", "noise", "variation"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.randomdir", "Random Direction", "VFX/Random", "A random unit vector (uniform over the sphere).");
        d.outputs = {out("Direction", V3)};
        d.options = {choice("Mode", {"Constant per Particle", "Every Frame"})};
        d.emit = [](EmitContext& c) { c.line(c.output(0) + " = vfxRandomDirection(" + (c.choice("Mode") == 1 ? "SEED" : "P.seed") + ", " + id(c) + ");"); };
        add(d);
    }
    {
        NodeDef d = def("vfx.op.time", "Effect Time", "VFX/Time", "Seconds since the effect started (play rate applied), this step's seconds, the frames it has played.");
        d.outputs = {out("Time", F), out("Delta Time", F), out("Frame", F)};
        d.code = "$o0 = vfxTotalTime();\n$o1 = vfxDeltaTime();\n$o2 = vfxPush.time.z;";
        add(d);
    }
    {
        NodeDef d = def("vfx.op.ids", "Particle Index", "VFX/Attributes", "The particle's id (unique per system) and, in Initialize, its spawn index.");
        d.outputs = {out("Particle Id", F), out("Spawn Index", F)};
        d.code = "$o0 = float(P.particleId);\n$o1 = float(VFX_SPAWN_INDEX);";
        add(d);
    }
    {
        NodeDef d = def("vfx.op.effect", "Effect Transform", "VFX/Space", "The effect's entity: its position, scale and axes (world space).");
        d.outputs = {out("Position", V3), out("Scale", V3), out("Right", V3), out("Up", V3), out("Forward", V3)};
        d.code =
            "$o0 = vfxToAbsolute(vfxEffectPosition());\n$o1 = vfxEffectScale();\n$o2 = normalize(vfxLocalToWorldDir(float3(1, 0, 0)));\n$o3 = normalize(vfxLocalToWorldDir(float3(0, 1, 0)));\n"
            "$o4 = normalize(vfxLocalToWorldDir(float3(0, 0, -1)));";
        add(d);
    }
    {
        NodeDef d = def("vfx.op.space", "Change Space", "VFX/Space", "Between the effect's space (local) and the world, for a position or a direction.");
        d.inputs = {in("In", V3)};
        d.outputs = {out("Out", V3)};
        d.options = {choice("From", {"Local", "World", "Simulation"}), choice("To", {"World", "Local", "Simulation"}), choice("Kind", {"Position", "Direction"})};
        d.emit = [](EmitContext& c) {
            const bool dir = c.choice("Kind") == 1;
            const int from = c.choice("From"), to = c.choice("To");
            // into world, then out of it
            std::string v = c.input(0);
            if (from == 0) v = std::string(dir ? "vfxLocalToWorldDir(" : "vfxLocalToWorld(") + v + ")";
            else if (from == 2) v = dir ? "vfxSimDirToWorld(" + v + ")" : "vfxSimToWorld(vfxGraphToSim(" + v + "))";
            else if (!dir) v = "vfxFromAbsolute(" + v + ")";
            if (to == 1) v = std::string(dir ? "vfxWorldToLocalDir(" : "vfxWorldToLocal(") + v + ")";
            else if (to == 2) v = dir ? "vfxWorldDirToSim(" + v + ")" : "vfxSimToGraph(vfxWorldToSim(" + v + "))";
            else if (!dir) v = "vfxToAbsolute(" + v + ")";
            c.line(c.output(0) + " = " + v + ";");
        };
        add(d);
    }
    {
        NodeDef d = def("vfx.op.curve", "Sample Curve", "VFX/Curves", "A curve's value at T (unconnected: the particle's age over its lifetime).");
        d.inputs = {in("T", F)};
        d.outputs = {out("Out", F)};
        d.options = {text("Curve", "0:0, 0.5:1, 1:0")};
        d.emit = [](EmitContext& c) {
            const std::string fn = "vfxCurve" + std::to_string(c.node().id);
            c.global(fn, curveFunction(fn, parseCurve(c.text("Curve"))));
            c.line(c.output(0) + " = " + fn + "(" + (c.connected(0) ? c.input(0) : std::string(kAge01)) + ");");
        };
        d.keywords = {"animation curve", "over life", "graph"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.gradient", "Sample Gradient", "VFX/Curves", "A gradient's color at T (unconnected: the particle's age over its lifetime).");
        d.inputs = {in("T", F)};
        d.outputs = {out("Color", V3), out("Alpha", F), out("RGBA", V4)};
        d.options = {text("Gradient", "0:1 1 1 1, 1:0 0 0 1")};
        d.emit = [](EmitContext& c) {
            const std::string fn = "vfxGradient" + std::to_string(c.node().id);
            c.global(fn, gradientFunction(fn, parseGradient(c.text("Gradient"))));
            c.line(c.output(2) + " = " + fn + "(" + (c.connected(0) ? c.input(0) : std::string(kAge01)) + ");");
            c.line(c.output(0) + " = " + c.output(2) + ".rgb;");
            c.line(c.output(1) + " = " + c.output(2) + ".a;");
        };
        d.keywords = {"color ramp", "lut"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.noise3d", "Noise 3D", "VFX/Noise",
                        "Fractal 3D noise at a position (unconnected: the particle's, world space): Value, Perlin or Cellular; a number "
                        "in about -1..1 and a vector of three of them.");
        d.inputs = {in("Position", V3), in("Frequency", F, {1, 0, 0, 0}), in("Octaves", F, {2, 0, 0, 0}), in("Roughness", F, {0.5f, 0, 0, 0}),
                    in("Lacunarity", F, {2, 0, 0, 0})};
        d.outputs = {out("Noise", F), out("Vector", V3)};
        d.options = {choice("Type", {"Perlin", "Value", "Cellular"})};
        d.emit = [](EmitContext& c) {
            static const int types[] = {1, 0, 2};
            const std::string p = "(" + noisePosition(c) + ") * " + c.input(1);
            const std::string args = ", " + std::to_string(types[std::clamp(c.choice("Type"), 0, 2)]) + ", int(clamp(" + c.input(2) + ", 1.0, 8.0)), " + c.input(3) +
                                     ", " + c.input(4) + ")";
            c.line(c.output(0) + " = vfxFractalNoise(" + p + args + ";");
            c.line(c.output(1) + " = vfxFractalNoise3(" + p + args + ";");
        };
        d.keywords = {"perlin", "fbm", "simplex", "voronoi", "random field"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.curl", "Curl Noise", "VFX/Noise", "A swirling vector field without sinks at a position (unconnected: the particle's, world space).");
        d.inputs = {in("Position", V3), in("Frequency", F, {1, 0, 0, 0}), in("Octaves", F, {1, 0, 0, 0}), in("Roughness", F, {0.5f, 0, 0, 0}),
                    in("Lacunarity", F, {2, 0, 0, 0})};
        d.outputs = {out("Vector", V3)};
        d.emit = [](EmitContext& c) {
            const std::string p = "(" + noisePosition(c) + ") * " + c.input(1);
            c.line(c.output(0) + " = vfxCurlNoise(" + p + ", int(clamp(" + c.input(2) + ", 1.0, 8.0)), " + c.input(3) + ", " + c.input(4) + ");");
        };
        d.keywords = {"turbulence", "flow", "swirl"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.sdf", "Distance to Shape", "VFX/Shapes",
                        "Signed distance from a position (unconnected: the particle's, world space) to a sphere (Size.x = radius), a box "
                        "(Size) or a torus around Y (Size.x major, Size.y minor radius); negative inside. Direction: away from the surface.");
        d.inputs = {in("Position", V3), in("Center", V3), in("Size", V3, {1, 1, 1, 0})};
        d.outputs = {out("Distance", F), out("Direction", V3)};
        d.options = {choice("Shape", {"Sphere", "Box", "Torus"})};
        d.emit = [](EmitContext& c) {
            const std::string p = c.connected(0) ? "(" + c.input(0) + " - " + c.input(1) + ")" : "(" + std::string(kWorldPosition) + " - " + worldInput(c, 1) + ")";
            const std::string n = "f" + std::to_string(c.node().id);
            std::string sd;
            switch (c.choice("Shape")) {
                case 1: sd = "vfxSdBox(q, " + c.input(2) + " * 0.5)"; break;
                case 2: sd = "vfxSdTorus(q, " + c.input(2) + ".x, " + c.input(2) + ".y)"; break;
                default: sd = "vfxSdSphere(q, " + c.input(2) + ".x)"; break;
            }
            c.global("vfxsdf" + std::to_string(c.node().id), "float " + n + "_sd(float3 q) { return " + sd + "; }\n");
            c.line("float3 " + n + "_p = " + p + ";");
            c.line(c.output(0) + " = " + n + "_sd(" + n + "_p);");
            c.line(c.output(1) + " = normalize(float3(" + n + "_sd(" + n + "_p + float3(1e-3, 0, 0)) - " + c.output(0) + ", " + n + "_sd(" + n +
                   "_p + float3(0, 1e-3, 0)) - " + c.output(0) + ", " + n + "_sd(" + n + "_p + float3(0, 0, 1e-3)) - " + c.output(0) + ") + 1e-9);");
        };
        d.keywords = {"sdf", "signed distance", "sphere", "box"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.spherical", "Spherical to Cartesian", "VFX/Shapes", "A point from radius and angles (degrees): Azimuth around Y, Elevation above XZ.");
        d.inputs = {in("Radius", F, {1, 0, 0, 0}), in("Azimuth", F), in("Elevation", F)};
        d.outputs = {out("Position", V3)};
        d.code = "$o0 = float3(cos(radians($i2)) * cos(radians($i1)), sin(radians($i2)), cos(radians($i2)) * sin(radians($i1))) * $i0;";
        add(d);
    }
    {
        NodeDef d = def("vfx.op.rotate3d", "Rotate 3D", "VFX/Shapes", "Turns a vector around an axis by Angle degrees.");
        d.inputs = {in("Vector", V3, {1, 0, 0, 0}), in("Axis", V3, {0, 1, 0, 0}), in("Angle", F, {90, 0, 0, 0})};
        d.outputs = {out("Out", V3)};
        d.code = "$o0 = vfxRotateAxis($i0, $i1, $i2);";
        add(d);
    }
    {
        NodeDef d = def("vfx.op.oscillator", "Oscillator", "VFX/Time", "A wave over time (unconnected: the effect's time): Sine, Square, Triangle or Sawtooth.");
        d.inputs = {in("Time", F), in("Frequency", F, {1, 0, 0, 0}), in("Amplitude", F, {1, 0, 0, 0}), in("Phase", F), in("Offset", F)};
        d.outputs = {out("Out", F)};
        d.options = {choice("Wave", {"Sine", "Square", "Triangle", "Sawtooth"})};
        d.emit = [](EmitContext& c) {
            const std::string x = "((" + (c.connected(0) ? c.input(0) : std::string("vfxTotalTime()")) + ") * " + c.input(1) + " + " + c.input(3) + ")";
            std::string w;
            switch (c.choice("Wave")) {
                case 1: w = "(frac(" + x + ") < 0.5 ? 1.0 : -1.0)"; break;
                case 2: w = "(1.0 - 4.0 * abs(frac(" + x + " + 0.25) - 0.5))"; break;
                case 3: w = "(frac(" + x + ") * 2.0 - 1.0)"; break;
                default: w = "sin(" + x + " * 6.28318530718)"; break;
            }
            c.line(c.output(0) + " = " + w + " * " + c.input(2) + " + " + c.input(4) + ";");
        };
        d.keywords = {"wave", "pulse", "sine", "blink"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.camera", "Camera (VFX)", "VFX/Space", "The camera: position, where it looks, and how far the particle is from it.");
        d.outputs = {out("Position", V3), out("Forward", V3), out("Right", V3), out("Up", V3), out("Distance", F)};
        d.code =
            "$o0 = vfxToAbsolute(vfxCameraPosition());\n$o1 = meFrame.cameraDir.xyz;\n$o2 = meFrame.invView[0].xyz;\n$o3 = meFrame.invView[1].xyz;\n"
            "$o4 = length(vfxSimToWorld(P.position) - vfxCameraPosition());";
        add(d);
    }
    {
        NodeDef d = def("vfx.op.scenecolor", "Scene Color", "VFX/Scene",
                        "Outputs only: the scene behind the particle (what was drawn before the transparent objects), for distortion and "
                        "heat haze: offset UV by a noise and use it as Base Color of an unlit Alpha output. UV unconnected: right behind.");
        d.inputs = {in("UV", V2)};
        d.outputs = {out("Color", V3)};
        d.stage = StageRule::FragmentOnly;
        d.emit = [](EmitContext& c) {
            const std::string uv = c.connected(0) ? c.input(0) : std::string("float2(IN.screenPos.x, 1.0 - IN.screenPos.y)");
            c.line(c.output(0) + " = vfxSceneColor.SampleLevel(" + uv + ", 0).rgb;");
        };
        d.keywords = {"distortion", "refraction", "heat haze", "grab pass", "opaque texture"};
        add(d);
    }
    {
        NodeDef d = def("vfx.op.collided", "Collided", "VFX/Attributes", "Update: 1 when a collision block above hit something this frame.");
        d.outputs = {out("Collided", F)};
        d.emit = [](EmitContext& c) { c.line(c.output(0) + " = " + (currentContext() == ContextKind::Update ? "collided" : "0.0") + ";"); };
        add(d);
    }
}

std::string number(float v) { return floatLiteral(v); }

}  // namespace

// ------------------------------------------------------------------------------------ tables

ContextKind contextKind(const std::string& type) {
    if (type == "vfx.ctx.event") return ContextKind::Event;
    if (type == "vfx.ctx.spawn") return ContextKind::Spawn;
    if (type == "vfx.ctx.init") return ContextKind::Initialize;
    if (type == "vfx.ctx.update") return ContextKind::Update;
    if (type == "vfx.ctx.quad") return ContextKind::OutputQuad;
    if (type == "vfx.ctx.mesh") return ContextKind::OutputMesh;
    if (type == "vfx.ctx.light") return ContextKind::OutputLight;
    if (type == "vfx.ctx.strip") return ContextKind::OutputStrip;
    return ContextKind::None;
}

const char* contextTitle(ContextKind k) {
    switch (k) {
        case ContextKind::Event: return "Event";
        case ContextKind::Spawn: return "Spawn";
        case ContextKind::Initialize: return "Initialize Particle";
        case ContextKind::Update: return "Update Particle";
        case ContextKind::OutputQuad: return "Output Particle Quad";
        case ContextKind::OutputMesh: return "Output Particle Mesh";
        case ContextKind::OutputLight: return "Output Particle Light";
        case ContextKind::OutputStrip: return "Output Particle Strip";
        default: return "";
    }
}

uint8_t blockContexts(const std::string& type) {
    auto it = blockTable().find(type);
    return it == blockTable().end() ? 0 : it->second;
}
bool isBlock(const std::string& type) { return blockContexts(type) != 0; }

uint8_t contextBit(ContextKind k) {
    switch (k) {
        case ContextKind::Spawn: return kSpawnBlock;
        case ContextKind::Initialize: return kInitBlock;
        case ContextKind::Update: return kUpdateBlock;
        case ContextKind::OutputQuad:
        case ContextKind::OutputMesh:
        case ContextKind::OutputStrip:
        case ContextKind::OutputLight: return kOutputBlock;
        default: return 0;
    }
}

const std::vector<Attribute>& attributes() {
    static const std::vector<Attribute> a = {
        {"position", "Position", V3, {0, 0, 0, 0}},
        {"velocity", "Velocity", V3, {0, 1, 0, 0}},
        {"color", "Color", V3, {1, 1, 1, 0}, true},
        {"alpha", "Alpha", F, {1, 0, 0, 0}},
        {"size", "Size", F, {0.1f, 0, 0, 0}},
        {"scale", "Scale", V3, {1, 1, 1, 0}},
        {"lifetime", "Lifetime", F, {1, 0, 0, 0}},
        {"age", "Age", F, {0, 0, 0, 0}},
        {"angle", "Angle", V3, {0, 0, 0, 0}},
        {"angularVelocity", "Angular Velocity", V3, {0, 0, 0, 0}},
        {"mass", "Mass", F, {1, 0, 0, 0}},
        {"texIndex", "Texture Index", F, {0, 0, 0, 0}},
        {"pivot", "Pivot", V3, {0, 0, 0, 0}},
        {"targetPosition", "Target Position", V3, {0, 0, 0, 0}},
        {"particleId", "Particle Id", F, {0, 0, 0, 0}, false, true},
    };
    return a;
}

const Attribute* findAttribute(const std::string& name) {
    for (const Attribute& a : attributes())
        if (name == a.name) return &a;
    return nullptr;
}

bool isNumericOption(const OptionDef& o) {
    if (!o.choices.empty() || o.defaultText.empty()) return false;
    for (char ch : o.defaultText)
        if (!(std::isdigit(static_cast<unsigned char>(ch)) || ch == ' ' || ch == '.' || ch == '-')) return false;
    return true;
}

// ------------------------------------------------------------------------------------ curves

Curve parseCurve(const std::string& text) {
    Curve curve;
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first != std::string::npos && (text[first] == '[' || text[first] == '{')) {
        curveFromJson(nlohmann::json::parse(text, nullptr, false), curve);
    } else {
        std::vector<std::pair<float, float>> points;
        std::stringstream ss(text);
        std::string item;
        while (std::getline(ss, item, ',')) {
            float t = 0, v = 0;
            if (std::sscanf(item.c_str(), " %f : %f", &t, &v) == 2) points.emplace_back(t, v);
        }
        curve = Curve::eased(points);
    }
    if (curve.empty()) curve = Curve::eased({{0.0f, 1.0f}});
    return curve;
}

std::string formatCurve(const Curve& curve) {
    const auto shortest = [](float v) {  // the fewest digits that read back as the same number
        char buf[32];
        for (int digits = 6; digits <= 9; ++digits) {
            std::snprintf(buf, sizeof(buf), "%.*g", digits, static_cast<double>(v));
            if (std::strtof(buf, nullptr) == v) break;
        }
        return std::string(buf);
    };
    std::string s;
    for (const CurveKey& k : curve.keys) {
        if (!s.empty()) s += ", ";
        s += shortest(k.time) + ":" + shortest(k.value);
    }
    return parseCurve(s) == curve ? s : curveToJson(curve).dump();
}

std::vector<GradientKey> parseGradient(const std::string& text) {
    std::vector<GradientKey> keys;
    std::stringstream ss(text);
    std::string item;
    while (std::getline(ss, item, ',')) {
        GradientKey k;
        const int n = std::sscanf(item.c_str(), " %f : %f %f %f %f", &k.t, &k.c[0], &k.c[1], &k.c[2], &k.c[3]);
        if (n >= 4) {
            if (n == 4) k.c[3] = 1.0f;
            keys.push_back(k);
        }
    }
    std::stable_sort(keys.begin(), keys.end(), [](const GradientKey& a, const GradientKey& b) { return a.t < b.t; });
    if (keys.empty()) keys.push_back({});
    return keys;
}

std::string formatGradient(const std::vector<GradientKey>& keys) {
    std::string s;
    for (const GradientKey& k : keys) {
        if (!s.empty()) s += ", ";
        char buf[128];
        std::snprintf(buf, sizeof(buf), "%g:%g %g %g %g", static_cast<double>(k.t), static_cast<double>(k.c[0]), static_cast<double>(k.c[1]),
                      static_cast<double>(k.c[2]), static_cast<double>(k.c[3]));
        s += buf;
    }
    return s;
}

void evaluateGradient(const std::vector<GradientKey>& keys, float t, float out[4]) {
    if (keys.empty()) {
        for (int i = 0; i < 4; ++i) out[i] = 1.0f;
        return;
    }
    const GradientKey* a = &keys.front();
    const GradientKey* b = &keys.front();
    float u = 0.0f;
    if (t > keys.front().t) {
        a = b = &keys.back();
        for (size_t i = 1; i < keys.size(); ++i)
            if (t <= keys[i].t) {
                a = &keys[i - 1];
                b = &keys[i];
                u = (t - a->t) / std::max(b->t - a->t, 1e-6f);
                break;
            }
    }
    for (int i = 0; i < 4; ++i) out[i] = a->c[i] + (b->c[i] - a->c[i]) * u;
}

std::string curveFunction(const std::string& name, const Curve& curve) {
    std::string s = "float " + name + "(float t)\n{\n";
    const std::vector<CurveKey>& keys = curve.keys;
    if (keys.empty()) return s + "    return 0.0;\n}\n";
    const CurveKey &first = keys.front(), &last = keys.back();
    if (last.time > first.time) {
        const auto outside = [&](CurveWrap wrap, const char* where, const CurveKey& end) {
            const std::string when = std::string("    if (t ") + where + " " + number(end.time) + ") ";
            if (wrap == CurveWrap::Extend) s += when + "return " + number(end.value) + " + " + number(curve.slope(end.time)) + " * (t - " + number(end.time) + ");\n";
            else if (wrap != CurveWrap::Hold)
                s += when + "t = " + (wrap == CurveWrap::Loop ? "vfxCurveLoop" : "vfxCurvePingPong") + "(t, " + number(first.time) + ", " + number(last.time) + ");\n";
        };
        outside(curve.before, "<", first);
        outside(curve.after, ">", last);
    }
    // a piece that starts and ends with a slope
    const auto cubic = [&](float t0, float v0, float m0, float t1, float v1, float m1) {
        s += "    if (t <= " + number(t1) + ") return vfxCurveCubic(t, " + number(t0) + ", " + number(v0) + ", " + number(m0) + ", " + number(t1) + ", " + number(v1) + ", " +
             number(m1) + ");\n";
    };
    s += "    if (t <= " + number(first.time) + ") return " + number(first.value) + ";\n";
    for (size_t i = 1; i < keys.size(); ++i) {
        const CurveKey &a = keys[i - 1], &b = keys[i];
        const auto plain = [](float weight) { return std::fabs(weight - 1.0f / 3.0f) < 1e-4f; };
        const bool even = plain(a.outWeight) && plain(b.inWeight);
        if (a.interpolation == CurveInterpolation::Constant) {
            s += "    if (t < " + number(b.time) + ") return " + number(a.value) + ";\n";
        } else if (a.interpolation == CurveInterpolation::Linear || (even && a.outTangent == 0.0f && b.inTangent == 0.0f)) {
            s += "    if (t <= " + number(b.time) + ") return vfxCurveSegment(t, " + number(a.time) + ", " + number(a.value) + ", " + number(b.time) + ", " + number(b.value) +
                 ", " + (a.interpolation == CurveInterpolation::Linear ? "0" : "1") + ");\n";
        } else if (even || b.time <= a.time) {
            cubic(a.time, a.value, a.outTangent, b.time, b.value, b.inTangent);
        } else {  // handles that reach further or less: in pieces, closer together at the ends where it bends most
            constexpr int kPieces = 12;
            float t0 = a.time, v0 = a.value, m0 = a.outTangent;
            for (int p = 1; p <= kPieces; ++p) {
                const float u = static_cast<float>(p) / kPieces;
                const bool end = p == kPieces;
                const float t1 = end ? b.time : a.time + (b.time - a.time) * u * u * (3.0f - 2.0f * u);
                const float v1 = end ? b.value : curve.evaluate(t1), m1 = end ? b.inTangent : curve.slope(t1);
                cubic(t0, v0, m0, t1, v1, m1);
                t0 = t1, v0 = v1, m0 = m1;
            }
        }
    }
    s += "    return " + number(last.value) + ";\n}\n";
    return s;
}

std::string gradientFunction(const std::string& name, const std::vector<GradientKey>& keys) {
    auto linear = [](const GradientKey& k) {
        auto lin = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((std::max(c, 0.0f) + 0.055f) / 1.055f, 2.4f); };
        return "float4(" + number(lin(k.c[0])) + ", " + number(lin(k.c[1])) + ", " + number(lin(k.c[2])) + ", " + number(k.c[3]) + ")";
    };
    std::string s = "float4 " + name + "(float t)\n{\n";
    if (keys.empty()) return s + "    return 1.0;\n}\n";
    s += "    if (t <= " + number(keys.front().t) + ") return " + linear(keys.front()) + ";\n";
    for (size_t i = 1; i < keys.size(); ++i)
        s += "    if (t <= " + number(keys[i].t) + ") return lerp(" + linear(keys[i - 1]) + ", " + linear(keys[i]) + ", saturate((t - " + number(keys[i - 1].t) +
             ") / " + number(std::max(keys[i].t - keys[i - 1].t, 1e-6f)) + "));\n";
    s += "    return " + linear(keys.back()) + ";\n}\n";
    return s;
}

// ------------------------------------------------------------------------------------ registration

void registerVfxNodes(NodeLibrary& lib) {
    if (lib.find("vfx.ctx.spawn")) return;  // once (the library may be shared)
    registerContexts(lib);
    registerSpawnBlocks(lib);
    registerAttributeBlocks(lib);
    registerShapeBlocks(lib);
    registerForceBlocks(lib);
    registerCollisionBlocks(lib);
    registerLifeBlocks(lib);
    registerEventBlocks(lib);
    registerOutputBlocks(lib);
    registerOperators(lib);
}

}  // namespace me::vfxgraph

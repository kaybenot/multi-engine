// Layers: surfaces blended from several sets of textures (me_layers.slang, docs/design/layered-surfaces.md).
#include "NodeLibrary.h"

namespace me::shadergraph {

void registerLayerNodes(NodeLibrary& lib) {
    const PortType F = PortType::Float, V3 = PortType::Vec3, V4 = PortType::Vec4, B = PortType::Bool, TEX = PortType::Texture2D;
    {
        NodeDef d;
        d.id = "layers.weights";
        d.name = "Layer Weights";
        d.category = "Layers";
        d.description =
            "How much of each layer a mesh wants here, from its vertex colors: red, green, blue and alpha are layers 1 to 4, Base is what "
            "they leave. In C# MeshData.Layers sets them; in a modeling program paint the vertex colors.";
        d.inputs = {inBound("Weights", V4, Binding::VertexColor)};
        d.outputs = {out("Base", F), out("Layer 1", F), out("Layer 2", F), out("Layer 3", F), out("Layer 4", F)};
        d.code =
            "float4 $N_w;\nmeLayerWeights($i0, $o0, $N_w);\n$o1 = $N_w.x;\n$o2 = $N_w.y;\n$o3 = $N_w.z;\n$o4 = $N_w.w;";
        d.keywords = {"splat", "vertex color", "blend", "terrain", "ground"};
        lib.add(d);
    }
    {
        NodeDef d;
        d.id = "layers.add";
        d.name = "Add Layer";
        d.category = "Layers";
        d.description =
            "Adds one layer of textures to a surface: connect the three sums of the layer before it, and the last layer to Blend Layers. "
            "As many as you like, in any order. ORM Map: occlusion, roughness, metallic and, in alpha, the height that decides what "
            "stands out where layers meet (Height Blend 0: only the weights decide, 1: hard edges). Placed in the world from above, Size "
            "meters per repeat; Three Sides also from the sides (cliffs), Mesh UV with the mesh's own texture coordinates. Far away a 4 "
            "times larger copy is mixed in, so that the repetition does not show. Weight 0 costs nothing.";
        PortDef normal = in("Normal Map", TEX);
        normal.texture = TextureDefault::Normal;
        d.inputs = {in("Color Sum", V4),
                    in("Normal Sum", V4),
                    in("Surface Sum", V4),
                    in("Weight", F, {1, 0, 0, 0}),
                    in("Base Map", TEX),
                    normal,
                    in("ORM Map", TEX),
                    inColor("Color", {1, 1, 1, 1}),
                    in("Normal Strength", F, {1, 0, 0, 0}),
                    in("Smoothness", F),
                    in("Metallic", F),
                    in("Size", F, {2, 0, 0, 0}),
                    in("Three Sides", B),
                    in("Mesh UV", B),
                    in("Height Offset", F),
                    in("Height Blend", F, {0.35f, 0, 0, 0}),
                    in("Far Tiling", F, {0.35f, 0, 0, 0}),
                    in("Far Distance", F, {35, 0, 0, 0})};
        d.outputs = {out("Color Sum", V4), out("Normal Sum", V4), out("Surface Sum", V4)};
        d.stage = StageRule::FragmentOnly;
        d.code =
            "MELayer $N_l = { $i3, ($i7).rgb, $i8, $i9, $i10, $i11, $i12, $i13, $i14, $i15, $i16, $i17 };\n"
            "MELayerSum $N_s = { $i0, $i1, $i2 };\n"
            "$N_s = meAddLayer($N_s, IN, $tex4, $tex5, $tex6, $N_l);\n"
            "$o0 = $N_s.color;\n$o1 = $N_s.normal;\n$o2 = $N_s.surface;";
        d.keywords = {"splat", "blend", "terrain", "ground", "height blend", "triplanar", "texture"};
        lib.add(d);
    }
    {
        NodeDef d;
        d.id = "layers.blend";
        d.name = "Blend Layers";
        d.category = "Layers";
        d.description =
            "The surface that the layers added before it make together: connect it to the Fragment node. Normal is in tangent space as a new "
            "graph expects it, Normal (World) is for graphs whose normal space is World.";
        d.inputs = {in("Color Sum", V4), in("Normal Sum", V4), in("Surface Sum", V4)};
        d.outputs = {out("Color", V3), out("Normal", V3), out("Normal (World)", V3), out("Metallic", F), out("Smoothness", F), out("Occlusion", F)};
        d.stage = StageRule::FragmentOnly;
        d.code =
            "MELayerSum $N_s = { $i0, $i1, $i2 };\n"
            "meBlendLayers($N_s, IN, $o0, $o2, $o3, $o4, $o5);\n"
            "$o1 = float3(dot($o2, IN.tangentWS), dot($o2, IN.bitangentWS), dot($o2, IN.normalWS));";
        d.keywords = {"splat", "terrain", "ground"};
        lib.add(d);
    }
}

}  // namespace me::shadergraph

using System.Numerics;

namespace MultiEngine.Tests;

internal static unsafe partial class Program
{
    // What a shader reads from the vertex color must be the weight that went in (me_layers.slang).
    private static void LayerWeights()
    {
        static float Linear(byte b)
        {
            float c = b / 255f;
            return c <= 0.04045f ? c / 12.92f : MathF.Pow((c + 0.055f) / 1.055f, 2.4f);
        }
        static Vector4 Read(Vector4 weights)
        {
            Color32 c = MeshData.LayerColor(weights);
            return new(Linear(c.R), Linear(c.G), Linear(c.B), c.A / 255f);
        }
        Check(MeshData.LayerColor(Vector4.Zero) == new Color32(0, 0, 0, 0), "nothing: the base alone");
        Check(MeshData.LayerColor(Vector4.UnitX) == new Color32(255, 0, 0, 0) && MeshData.LayerColor(Vector4.UnitW) == new Color32(0, 0, 0, 255), "one layer alone");
        for (float w = 0; w <= 1; w += 0.05f)
        {
            var mixed = new Vector4(w * 0.4f, w * 0.3f, w * 0.2f, w * 0.1f);
            Check(Vector4.Abs(Read(mixed) - mixed).Length() < 0.008f, $"weights of {w}");
        }
        Vector4 more = Read(new Vector4(3, 1, -5, 0));  // more than 1 in total, one below 0
        Check((more - new Vector4(0.75f, 0.25f, 0, 0)).Length() < 0.008f, "shared when they make more than 1");

        var mesh = new MeshData();
        mesh.Layers.Add(Vector4.UnitX);
        mesh.Clear();
        Check(mesh.Layers.Count == 0, "Clear empties them");
    }
}

namespace MultiEngine.Tests;

internal static partial class Program
{
    // The hash is what the engine finds a shape by, so it must be the one of BlendShapes.cpp (FNV-1a of the UTF-8 name).
    private static void BlendShapeComponent()
    {
        Check(BlendShapes.Hash("") == 0x811C9DC5 && BlendShapes.Hash("a") == 0xE40C292C && BlendShapes.Hash("foobar") == 0xBF9CF968, "FNV-1a");
        Check(BlendShapes.Hash("uśmiech") != BlendShapes.Hash("usmiech"), "names in any language");
        string longName = new('x', 1000);
        Check(BlendShapes.Hash(longName) != BlendShapes.Hash(longName + "x"), "long names");

        var face = new BlendShapes();
        Check(!face.TryGet("smile", out float weight) && weight == 0, "nothing set at first");
        Check(face.Set("smile", 0.5f) && face.Set("blink", 1) && face.Set("smile", -0.25f), "set");
        Check(face.TryGet("smile", out weight) && weight == -0.25f, "the last weight counts");
        face.Clear("smile");
        Check(!face.TryGet("smile", out _) && face.TryGet("blink", out weight) && weight == 1, "Clear takes only the one shape");
        face.Clear("smile");

        for (int i = 1; i < BlendShapes.Capacity; i++) Check(face.Set($"shape{i}", i), "room for Capacity shapes");
        Check(!face.Set("one more", 1), "full");
        Check(face.Set("shape7", 0) && face.TryGet("shape7", out weight) && weight == 0, "a shape that is there can still change");
        face.Clear("shape7");
        Check(face.Set("one more", 1) && face.TryGet("one more", out weight) && weight == 1, "a cleared place is used again");
        Check(face.TryGet($"shape{BlendShapes.Capacity - 1}", out weight) && weight == BlendShapes.Capacity - 1, "the others stay");
    }
}

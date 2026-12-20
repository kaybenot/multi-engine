using System.Text.Json;

namespace MultiEngine.Tests;

internal sealed class TestItemDefinition
{
    public string Name = "";
    public AssetRef Icon;
    public AssetRef Prefab = default;
    public Dictionary<AssetRef, int> Parts = new();
}

// The game's own data files: AssetRef in JSON (ids as hex text, also as keys) and Assets outside a running engine.
internal static partial class Program
{
    private static void AssetRefsInJson()
    {
        var options = new JsonSerializerOptions { IncludeFields = true };
        var item = new TestItemDefinition { Name = "Sword", Icon = new AssetRef(0x4b44c0b2497cad63), Parts = { [new AssetRef(0x1f)] = 2 } };
        string json = JsonSerializer.Serialize(item, options);
        Equal("{\"Name\":\"Sword\",\"Icon\":\"4b44c0b2497cad63\",\"Prefab\":\"\",\"Parts\":{\"000000000000001f\":2}}", json, "ids as hex text, none as an empty text");
        var back = JsonSerializer.Deserialize<TestItemDefinition>(json, options)!;
        Equal(item.Icon, back.Icon, "an id read back");
        Check(!back.Prefab.IsValid, "an empty text is no asset");
        Equal(2, back.Parts[new AssetRef(0x1f)], "an id as a dictionary key");

        // older data: the record's default shape and plain numbers still load
        var old = JsonSerializer.Deserialize<TestItemDefinition>("{\"Icon\":{\"Id\":31,\"IsValid\":true},\"Prefab\":42}", options)!;
        Equal(new AssetRef(31), old.Icon, "the older {\"Id\": n} form");
        Equal(new AssetRef(42), old.Prefab, "a number");
        Check(JsonSerializer.Deserialize<TestItemDefinition>("{\"Icon\":null}", options)!.Icon == AssetRef.None, "null is no asset");
        bool refused = false;
        try { JsonSerializer.Deserialize<TestItemDefinition>("{\"Icon\":\"not an id\"}", options); }
        catch (JsonException) { refused = true; }
        Check(refused, "a text that is not an id is an error, not a silent none");

        Check(AssetRef.TryParse("4b44c0b2497cad63", out var parsed) && parsed.Id == 0x4b44c0b2497cad63, "TryParse reads ToString");
        Check(AssetRef.TryParse(" 1F ", out parsed) && parsed.Id == 0x1f, "TryParse: spaces and upper case");
        Check(AssetRef.TryParse("", out parsed) && !parsed.IsValid, "TryParse: an empty text is none");
        Check(!AssetRef.TryParse("Assets/Items/Sword.json", out _), "TryParse: a path is not an id");

        // without the engine (tests, tools) there are no assets: nothing throws
        Check(Assets.ReadText(new AssetRef(1)) is null && Assets.PathOf(new AssetRef(1)) is null, "no engine: nothing to read");
        Check(Assets.All(AssetKind.Text, "Assets/Items").Count == 0 && !Assets.Find("Assets/a.json").IsValid && !Assets.Exists(new AssetRef(1)),
              "no engine: no assets");
    }
}

using MultiEngine;

namespace MultiEngine.Tests;

// Maps API pieces that need no server: [OnMaps] patterns, names of instances.
internal static partial class Program
{
    [OnMaps("Dungeon_*", "Arena")]
    private sealed class DungeonOnly { }

    private sealed class Everywhere { }

    private static void MapPatterns()
    {
        var a = new OnMapsAttribute("Dungeon_*", "Arena", "Town?");
        Check(a.Matches("Dungeon_Crypt") && a.Matches("dungeon_crypt") && a.Matches("Dungeon_"), "* matches any text, case-insensitive");
        Check(a.Matches("Arena") && !a.Matches("Arena2"), "an exact name");
        Check(a.Matches("Town1") && !a.Matches("Town") && !a.Matches("Town12"), "? is one character");
        Check(!a.Matches("") && !a.Matches("Main"), "other maps");
        Check(new OnMapsAttribute("*").Matches("") && new OnMapsAttribute("*_*").Matches("a_b") && !new OnMapsAttribute("*_*").Matches("ab"), "stars");
        Check(OnMapsAttribute.Allows(typeof(DungeonOnly), "Dungeon_Crypt") && !OnMapsAttribute.Allows(typeof(DungeonOnly), "Town"), "on a system");
        Check(OnMapsAttribute.Allows(typeof(Everywhere), "Town") && OnMapsAttribute.Allows(typeof(Everywhere), ""), "systems without it run everywhere");
        var info = new MapInstanceInfo("Dungeon_Crypt", new MapInstanceId(3), 2);
        Check(info.Name == "Dungeon_Crypt#3" && info.ToString() == "Dungeon_Crypt#3" && info.Id.IsValid && !MapInstanceId.None.IsValid, "names");
    }
}

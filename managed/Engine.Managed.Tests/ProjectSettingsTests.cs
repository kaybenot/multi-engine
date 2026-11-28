using System.Text.Json.Nodes;
using MultiEngine.Editor;
using MultiEngine.Runtime;

namespace MultiEngine.Tests;

[ProjectSettingsPage("Test Game", Section = "TestGame", Order = 2)]
internal sealed class TestGameSettingsPage : ProjectSettingsPage
{
    public override IReadOnlyCollection<string> ServerOnly => ["admin.password", "rules"];
    protected internal override void OnGui()
    {
        Set("characters.maxPerAccount", Get("characters.maxPerAccount", 4) + 1);
        Remove("obsolete");
    }
}

[ProjectSettingsPage("Other Page")]
internal sealed class OtherSettingsPage : ProjectSettingsPage
{
    protected internal override void OnGui() { }
}

internal enum TestQuality { Low, High }

// Settings of the game's own (ProjectSettings/<Section>.json): read by the game, edited by C# pages, stripped for clients.
internal static partial class Program
{
    private static void ProjectSettingsAccess()
    {
        var game = new JsonObject
        {
            ["server"] = new JsonObject { ["defaultAddress"] = "play.example.com:7777" },
            ["characters"] = new JsonObject { ["maxPerAccount"] = 6 },
            ["play"] = new JsonObject { ["enterDirectly"] = true, ["characters"] = new JsonArray("Ala", "", "Ola") },
            ["quality"] = "High",
            ["admin"] = new JsonObject { ["password"] = "secret", ["name"] = "root" },
            ["rules"] = new JsonObject { ["x"] = 1 },
        };
        var before = EngineEnvironment.Current;
        EngineEnvironment.Set(EngineRole.Client, "", new JsonObject { ["TestGame"] = game });
        try
        {
            Equal("play.example.com:7777", ProjectSettings.Get("TestGame", "server.defaultAddress", ""), "a text by a dotted path");
            Equal(6, ProjectSettings.Get("TestGame", "characters.maxPerAccount", 4), "a number");
            Check(ProjectSettings.Get("TestGame", "play.enterDirectly", false), "a bool");
            Equal("Ala,,Ola", string.Join(",", ProjectSettings.Get("TestGame", "play.characters", Array.Empty<string>())), "an array");
            Equal(3, ProjectSettings.Get("TestGame", "play.characters", new List<string>()).Count, "a list");
            Equal(TestQuality.High, ProjectSettings.Get("TestGame", "quality", TestQuality.Low), "an enum by name");
            Equal(4, ProjectSettings.Get("TestGame", "characters.missing", 4), "a missing key: the default");
            Equal(4, ProjectSettings.Get("TestGame", "server.defaultAddress", 4), "a value of another type: the default");
            Equal(7, ProjectSettings.Get("NoSuchSection", "a.b", 7), "a missing section: the default");
            Check(ProjectSettings.Has("TestGame") && !ProjectSettings.Has("NoSuchSection"), "Has");
            var copy = ProjectSettings.Section("TestGame")!;
            copy["server"]!["defaultAddress"] = "changed";
            Equal("play.example.com:7777", ProjectSettings.Get("TestGame", "server.defaultAddress", ""), "Section returns a copy");

            // the pages of the loaded code
            SettingsPages.TypesLoaded([typeof(OtherSettingsPage), typeof(TestGameSettingsPage), typeof(string)]);
            Equal("Other Page|Test Game", string.Join("|", SettingsPages.All.Select(p => p.Name)), "pages sorted by Order, then name");
            Equal("OtherPage", SettingsPages.All[0].Section, "the section defaults to the name without spaces");
            var page = SettingsPages.Instance("Test Game")!;
            Equal("TestGame", page.SectionName, "the page knows its section");
            page.Settings = new JsonObject { ["characters"] = new JsonObject { ["maxPerAccount"] = 2 }, ["obsolete"] = 1 };
            page.OnGui();
            Equal("{\"characters\":{\"maxPerAccount\":3}}", page.Settings.ToJsonString(), "Get / Set / Remove change the section");
            var fresh = new TestGameSettingsPage { Settings = new JsonObject() };
            fresh.OnGui();
            Equal(5, SettingsJson.Get(fresh.Settings, "characters.maxPerAccount", 0), "Set creates the objects on the way");

            // a game build's client: without the server-only keys; the project's section stays as it is
            var client = SettingsPages.ClientSections(EngineEnvironment.Section);
            var stripped = client["TestGame"] as JsonObject;
            Check(stripped is not null && client.Count == 1, "only sections with server-only keys are sent");
            Check(SettingsJson.Find(stripped, "admin.password") is null && SettingsJson.Find(stripped, "admin.name") is not null,
                  "a key inside an object is left out, its neighbours stay");
            Check(stripped!["rules"] is null && stripped["server"] is not null, "a whole object is left out");
            Equal("secret", ProjectSettings.Get("TestGame", "admin.password", ""), "the server's copy keeps everything");

            SettingsPages.TypesUnloading();
            Check(SettingsPages.All.Count == 0 && SettingsPages.Instance("Test Game") is null, "pages go with the scripts");
        }
        finally
        {
            SettingsPages.TypesUnloading();
            EngineEnvironment.Set(before.Role, before.ProjectDir, before.Settings, before.Modules, before.Args, before.Name);
        }
    }
}

using System.Text.Json.Nodes;
using MultiEngine.Editor;

namespace MultiEngine.Steamworks;

/// <summary>The editor's game build: the Steam library next to the client (docs/manual: packages, "build.side").</summary>
internal static class SteamBuild
{
    public static string? Handle(string json)
    {
        var request = JsonNode.Parse(json) as JsonObject;
        if ((string?)request?["op"] != "build.side") return null;
        return Side((string?)request["side"] ?? "", (string?)request["platform"] ?? "").ToJsonString();
    }

    /// <summary>What one side of a build gets. Without the library the game still runs, so that is a warning.</summary>
    internal static JsonObject Side(string side, string platform)
    {
        var answer = new JsonObject { ["build.side"] = true, ["ok"] = true };
        if (ProjectSettings.Section("Steam") is { } settings)
        {
            settings.Remove("sdkPath");  // folders of the developer's computer
            settings.Remove("library");
            answer["sections"] = new JsonObject { ["Steam"] = settings };
        }
        if (side != "client") return answer;
        if (Library(platform) is var (from, name) && from is not null && File.Exists(from))
            answer["files"] = new JsonArray(new JsonObject { ["from"] = from, ["to"] = name, ["why"] = "Steamworks SDK" });
        else
            answer["warnings"] = new JsonArray(
                $"Steam is not in the build: {name} is not there ({from ?? "set Project Settings > Steam > SDK folder"}). The game runs without Steam.");
        return answer;
    }

    internal static (string? From, string Name) Library(string platform)
    {
        (string folder, string name) = platform switch
        {
            "Linux" => ("linux64", "libsteam_api.so"),
            "macOS" or "MacOS" => ("osx", "libsteam_api.dylib"),
            _ => ("win64", "steam_api64.dll"),
        };
        string sdk = ProjectSettings.Get("Steam", "sdkPath", ""), library = ProjectSettings.Get("Steam", "library", "");
        if (sdk.Length == 0) sdk = Environment.GetEnvironmentVariable("ME_STEAMWORKS_SDK") ?? "";
        // a library given by itself is for one platform: this one
        if (library.Length > 0 && Path.GetFileName(library).Equals(name, StringComparison.OrdinalIgnoreCase)) return (library, name);
        return (sdk.Length > 0 ? Path.Combine(sdk, "redistributable_bin", folder, name) : null, name);
    }
}

/// <summary>Project Settings → Steam.</summary>
[ProjectSettingsPage("Steam")]
internal sealed class SteamSettingsPage : ProjectSettingsPage
{
    /// <inheritdoc/>
    protected override void OnGui()
    {
        Gui.Paragraph("Steam needs the game's app id and the Steamworks SDK, which you download from partner.steamgames.com under Valve's agreement.");
        int app = (int)Math.Min(Get("appId", 0u), int.MaxValue);
        if (Gui.Field("App id", ref app)) Set("appId", (uint)Math.Max(0, app));
        Gui.Hint("The game's number on Steam. 480 is Valve's test game Spacewar, for trying things before you have one.");
        Text("SDK folder", "sdkPath", "", "The unpacked SDK (with the folder redistributable_bin). Empty: the environment variable ME_STEAMWORKS_SDK. Game builds take the library from here.");
        Text("Steam library", "library", "", "Instead of the SDK folder: steam_api64.dll, libsteam_api.so or libsteam_api.dylib itself.");
        Gui.Header("Playing together");
        Toggle("Play over Steam's network", "networking", true,
               "A game opened to friends also takes them over Steam: no open port, and nobody sees the host's address.");
        Toggle("Steam friends only", "friendsOnly", true, "Off: everybody with the game who knows the host's SteamID can join over Steam.");
        Gui.Header("On Steam");
        Text("Status text", "displayToken", "#Status", "The token of the rich presence translation file on the partner site that shows the game's status (the package's documentation has the file).");
        Toggle("Always start through Steam", "restartThroughSteam", false,
               "A game started outside Steam closes and Steam starts it again. Leave it off for a game that is sold elsewhere too.");
    }

    private void Text(string label, string key, string fallback, string hint)
    {
        string value = Get(key, fallback);
        if (Gui.Field(label, ref value)) Set(key, value);
        Gui.Hint(hint);
    }

    private void Toggle(string label, string key, bool fallback, string hint)
    {
        bool value = Get(key, fallback);
        if (Gui.Field(label, ref value)) Set(key, value);
        Gui.Hint(hint);
    }
}

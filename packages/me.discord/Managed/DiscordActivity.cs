using System.Text.Json.Nodes;
using System.Text.Json.Serialization;
using MultiEngine.Social;

namespace MultiEngine.Discord;

/// <summary>A link under the status (label and https address).</summary>
internal sealed record DiscordButton
{
    [JsonPropertyName("label")] public string Label { get; init; } = "";
    [JsonPropertyName("url")] public string Url { get; init; } = "";
}

/// <summary>Settings of package me.discord (ProjectSettings/Discord.json).</summary>
internal sealed record DiscordSettings
{
    public string ApplicationId { get; init; } = "";
    public string Image { get; init; } = "";
    public string ImageText { get; init; } = "";
    public bool RegisterLaunch { get; init; } = true;
    public IReadOnlyList<DiscordButton> Buttons { get; init; } = [];

    public static DiscordSettings Read() => new()
    {
        ApplicationId = ProjectSettings.Get("Discord", "applicationId", "").Trim(),
        Image = ProjectSettings.Get("Discord", "image", ""),
        ImageText = ProjectSettings.Get("Discord", "imageText", ""),
        RegisterLaunch = ProjectSettings.Get("Discord", "registerLaunch", true),
        Buttons = ProjectSettings.Get("Discord", "buttons", Array.Empty<DiscordButton>()),
    };

    /// <summary>An id of Discord: only digits.</summary>
    public bool HasApplication => ApplicationId.Length is > 0 and < 32 && ApplicationId.All(char.IsAsciiDigit);
}

/// <summary>The game's status as Discord's activity object, within its limits.</summary>
internal static class DiscordActivity
{
    public const int MaxText = 128, MaxSecret = 128, MaxImage = 256, MaxLabel = 32, MaxUrl = 512;

    public static JsonObject Build(SocialStatus status, DiscordSettings settings, out string? problem)
    {
        problem = null;
        var info = status.Info;
        var activity = new JsonObject { ["type"] = 0, ["instance"] = status.JoinAddress is not null };
        Add(activity, "details", Text(info.Details));
        Add(activity, "state", Text(info.State));
        if (info.ShowTime)
            activity["timestamps"] = info.Until is { } until ? new JsonObject { ["end"] = until.ToUnixTimeSeconds() }
                                                             : new JsonObject { ["start"] = (info.Since ?? status.Started).ToUnixTimeSeconds() };
        var assets = new JsonObject();
        if (Image(info.Image ?? settings.Image) is { } image)
        {
            assets["large_image"] = image;
            Add(assets, "large_text", Text(info.Image is null ? info.ImageText ?? settings.ImageText : info.ImageText));
        }
        if (Image(info.SmallImage) is { } small)
        {
            assets["small_image"] = small;
            Add(assets, "small_text", Text(info.SmallImageText));
        }
        if (assets.Count > 0) activity["assets"] = assets;

        string? secret = status.JoinAddress;
        if (secret is { Length: > MaxSecret })
        {
            problem = $"the address to join is longer than Discord takes ({MaxSecret} characters): no Join button";
            secret = null;
        }
        var party = new JsonObject();
        if (secret is not null) party["id"] = status.PartyId;
        int size = status.PartySize, max = status.PartyMax;
        if (secret is not null || size > 0 && max > 0)
        {
            // Discord wants both numbers for a Join button, and room in the party
            size = Math.Max(size, 1);
            max = Math.Max(max, status.PartyMax > 0 ? size : size + 1);
            party["size"] = new JsonArray(size, max);
        }
        if (party.Count > 0) activity["party"] = party;
        if (secret is not null) activity["secrets"] = new JsonObject { ["join"] = secret };
        else if (Buttons(settings) is { Count: > 0 } buttons) activity["buttons"] = buttons;  // Discord refuses links beside a secret
        return activity;
    }

    private static JsonArray Buttons(DiscordSettings settings)
    {
        var list = new JsonArray();
        foreach (var button in settings.Buttons)
        {
            if (list.Count == 2) break;
            if (string.IsNullOrWhiteSpace(button.Label) || button.Url.Length > MaxUrl || !Uri.TryCreate(button.Url, UriKind.Absolute, out var url) || url.Scheme is not ("https" or "http")) continue;
            list.Add((JsonNode)new JsonObject { ["label"] = Cut(button.Label.Trim(), MaxLabel), ["url"] = button.Url });
        }
        return list;
    }

    private static void Add(JsonObject to, string key, string? value)
    {
        if (value is not null) to[key] = value;
    }

    private static string? Image(string? name) => string.IsNullOrWhiteSpace(name) || name.Length > MaxImage ? null : name.Trim();

    /// <summary>Between 2 and 128 characters, or nothing: Discord refuses the whole status otherwise.</summary>
    internal static string? Text(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        text = Cut(text.Trim(), MaxText);
        return text.Length < 2 ? text + "\u200B" : text;  // a space nobody sees
    }

    private static string Cut(string text, int max)
    {
        if (text.Length <= max) return text;
        int end = max - 1;
        if (char.IsHighSurrogate(text[end - 1])) end--;
        return text[..end] + "…";
    }
}

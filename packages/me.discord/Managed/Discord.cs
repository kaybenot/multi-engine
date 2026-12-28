using MultiEngine;
using MultiEngine.Discord;
using MultiEngine.Editor;
using MultiEngine.Social;

[assembly: PackageAssembly(typeof(DiscordPackage))]

namespace MultiEngine;

/// <summary>The player in Discord (<see cref="DiscordStatus.User"/>).</summary>
/// <param name="Id">Their id.</param>
/// <param name="Name">The name others see.</param>
/// <param name="AvatarUrl">The address of their picture; null without one.</param>
public sealed record DiscordUser(string Id, string Name, string? AvatarUrl);

/// <summary>
/// The Discord app on the player's computer (package me.discord). The status itself comes from <see cref="Presence"/> and
/// joining from <see cref="Joining"/>, the same for every platform; this only says who is there.
/// </summary>
/// <example>
/// <code>
/// if (DiscordStatus.User is { } user) greeting.Text = $"Hello, {user.Name}";
/// </code>
/// </example>
public static class DiscordStatus
{
    internal static DiscordConnection? Connection;

    /// <summary>The game is connected to a running Discord.</summary>
    public static bool IsConnected => Connection is { Connected: true };

    /// <summary>
    /// Who is signed in to Discord here; null while not connected. For a greeting or a picture, not to tell players apart: a
    /// server cannot check it (sign-in is package me.auth).
    /// </summary>
    public static DiscordUser? User => Connection?.User;
}

/// <summary>The C# side of package me.discord: whose the settings page is, for its translations.</summary>
internal sealed class DiscordPackage : ManagedPackage
{
    /// <inheritdoc/>
    public override string Id => "me.discord";
}

/// <summary>The Discord platform of package me.social.</summary>
internal sealed class DiscordPlatform : SocialPlatform
{
    private DiscordSettings _settings = new();
    private DiscordConnection? _connection;
    private bool _started;
    private string? _saidProblem;

    /// <inheritdoc/>
    public override string Id => "discord";

    /// <inheritdoc/>
    public override void Start()
    {
        if (_started) return;
        _started = true;
        _settings = DiscordSettings.Read();
        if (!_settings.HasApplication)
        {
            Log.Info("discord: no status: Project Settings > Discord > Application id is not set (from discord.com/developers)");
            return;
        }
        if (_settings.RegisterLaunch && !Session.InEditor)
            DiscordLaunch.Register(_settings.ApplicationId, ProjectSettings.Get("Player", "productName", "Game"), ProjectSettings.Get("Steam", "appId", 0u));
        Connect(new DiscordConnection(_settings.ApplicationId));
    }

    /// <summary>Takes a connection (tests: one to a stand-in of Discord).</summary>
    internal void Connect(DiscordConnection connection, DiscordSettings? settings = null)
    {
        if (settings is not null) _settings = settings;
        _started = true;
        _connection = DiscordStatus.Connection = connection;
        connection.Joined += secret => Joining.Raise(new JoinRequest { Address = secret, Platform = Id });
        connection.Asked += (id, name) => Ask(new JoinAsk(Id, id, name, yes => connection.Answer(id, yes)));
        connection.Start();
    }

    /// <inheritdoc/>
    public override void Update(SocialStatus? status, bool changed)
    {
        if (!changed || _connection is null) return;
        string? problem = null;
        _connection.SetActivity(status is null ? null : DiscordActivity.Build(status, _settings, out problem));
        if (problem is not null && problem != _saidProblem) Log.Warn($"discord: {problem}");
        _saidProblem = problem;
    }

    /// <inheritdoc/>
    public override void Stop()
    {
        _connection?.Dispose();
        _connection = DiscordStatus.Connection = null;
        _started = false;
    }
}

/// <summary>Project Settings → Discord.</summary>
[ProjectSettingsPage("Discord")]
internal sealed class DiscordSettingsPage : ProjectSettingsPage
{
    /// <inheritdoc/>
    protected override void OnGui()
    {
        Gui.Paragraph("The game's status on the player's Discord profile. Create an application on discord.com/developers: its name is what Discord shows as the game.");
        Text("Application id", "applicationId", "The number under General Information. Nothing is shown without it.");
        Text("Picture", "image", "The big picture: the name of an art asset of the application (Rich Presence > Art Assets) or an https address. A status of the game can have its own.");
        Text("Picture text", "imageText", "Shown over the picture.");
        bool register = Get("registerLaunch", true);
        if (Gui.Field("Discord starts the game", ref register)) Set("registerLaunch", register);
        Gui.Hint("Join also works when the game is not running. The game registers itself for the player's account on Windows and Linux.");
        Gui.Header("Links");
        Gui.Hint("Up to two buttons under the status, shown while nobody can join (Discord does not show both).");
        var buttons = Get("buttons", new List<DiscordButton>());
        for (int i = 0; i < 2; i++)
        {
            var button = i < buttons.Count ? buttons[i] : new DiscordButton();
            string label = button.Label, url = button.Url;
            Gui.PushId(i);
            bool changed = Gui.Field("Label", ref label);
            changed |= Gui.Field("Address", ref url);
            Gui.PopId();
            if (!changed) continue;
            while (buttons.Count <= i) buttons.Add(new DiscordButton());
            buttons[i] = new DiscordButton { Label = label, Url = url };
            while (buttons.Count > 0 && buttons[^1] is { Label: "", Url: "" }) buttons.RemoveAt(buttons.Count - 1);
            if (buttons.Count == 0) Remove("buttons");
            else Set("buttons", buttons);
        }
    }

    private void Text(string label, string key, string hint)
    {
        string value = Get(key, "");
        if (Gui.Field(label, ref value)) Set(key, value);
        Gui.Hint(hint);
    }
}

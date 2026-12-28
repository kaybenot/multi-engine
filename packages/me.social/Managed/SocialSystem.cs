using MultiEngine;
using MultiEngine.Editor;
using MultiEngine.Social;

[assembly: PackageAssembly(typeof(SocialPackage))]

namespace MultiEngine.Social;

/// <summary>The C# side of package me.social: finds the platforms among the types of the packages and the game.</summary>
internal sealed class SocialPackage : ManagedPackage
{
    /// <inheritdoc/>
    public override string Id => "me.social";
    /// <inheritdoc/>
    public override void OnTypesLoaded(IReadOnlyList<Type> types) => SocialHub.Instance.SetPlatforms(types);
    /// <inheritdoc/>
    public override void OnTypesUnloading() => SocialHub.Instance.ClearPlatforms();
}

/// <summary>Runs the platforms on the first player's client: what they show, and joining.</summary>
internal sealed class SocialSystem : ClientSystem
{
    private SocialSettings _settings = new();
    private bool _active;

    /// <inheritdoc/>
    public override void OnStart() => Begin();
    /// <inheritdoc/>
    public override void OnReload() => Begin();

    private void Begin()
    {
        _settings = SocialSettings.Read();
        // The first person on the screen is the one signed in to Steam and Discord. Test clients of play mode are nobody's.
        _active = ClientIndex == 0 && !OperatingSystem.IsBrowser() && (!Session.InEditor || _settings.InEditor);
        if (_active) SocialHub.Instance.ClientStarted();
    }

    /// <inheritdoc/>
    public override void OnTick(float dt)
    {
        if (!_active) return;
        var mode = Session.Mode;
        bool open = mode == SessionMode.Local && Session.IsOpenToNetwork;
        var view = new SessionView
        {
            Mode = mode,
            Open = open,
            PlatformAddress = open ? Session.PlatformAddress : null,
            JoinCode = open ? Session.JoinCode : null,
            PublicAddress = open ? Session.PublicAddress : null,
            NetworkPlayers = open ? Session.NetworkPlayers : 0,
            Address = mode == SessionMode.Remote ? Session.Address : null,
        };
        var frame = SocialHub.Instance.Update(view, _settings, Environment.TickCount64 / 1000.0);
        if (frame.JoinRequested) Events.Emit(new JoinRequested());
        for (int i = 0; i < frame.JoinAsked; i++) Events.Emit(new JoinAsked());
        if (frame.Connect is { } address) Session.Connect(address);  // says itself why when the game cannot
    }

    /// <inheritdoc/>
    public override void OnStop()
    {
        if (!_active) return;
        SocialHub.Instance.ClientStopped();
        if (Session.InEditor) SocialHub.Instance.StopPlatforms();  // play mode ended
    }
}

/// <summary>Project Settings → Status and Joining.</summary>
[ProjectSettingsPage("Status and Joining", Section = "Social")]
internal sealed class SocialSettingsPage : ProjectSettingsPage
{
    /// <inheritdoc/>
    protected override void OnGui()
    {
        Gui.Paragraph("What friends see on Steam and Discord, and how they join. The game sets its status with Presence.Set.");
        Toggle("Join automatically", "joinAutomatically", true,
               "A player who presses Join on a platform is connected at once, unless the game's code holds the request (Joining.Request).");
        Toggle("Share IP addresses", "shareIpAddress", false,
               "Friends may get a numeric address when nothing better is known (Steam, a join code, a server with a name). It tells them where the host lives.");
        Toggle("Also in the editor", "inEditor", false,
               "The first test client of play mode shows its status and takes invitations, like the built game.");
    }

    private void Toggle(string label, string key, bool fallback, string hint)
    {
        bool value = Get(key, fallback);
        if (Gui.Field(label, ref value)) Set(key, value);
        Gui.Hint(hint);
    }
}

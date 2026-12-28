using System.Text;
using MultiEngine.Editor;
using MultiEngine.Social;

[assembly: MultiEngine.PackageAssembly(typeof(MultiEngine.Steamworks.SteamPackage))]

namespace MultiEngine.Steamworks;

/// <summary>The Steam platform of package me.social: the game's status in the friends list, "Join game" and invitations.</summary>
internal sealed unsafe class SteamPlatform : SocialPlatform
{
    // Steam's messages (callbacks) this package reads.
    private const int OverlayActivated = 331, ServerChangeRequested = 332, JoinRequested = 337, NewLaunchCommand = 1014, StatsStored = 1102;
    private const int MaxText = 255;  // k_cchMaxRichPresenceValueLength with its zero

    private bool _running, _said;
    private readonly Dictionary<string, string> _shown = new(StringComparer.Ordinal);
    private static bool s_launchRead;

    /// <inheritdoc/>
    public override string Id => "steam";

    /// <inheritdoc/>
    public override void Start()
    {
        if (_running && Steam.IsRunning) return;
        uint app = ProjectSettings.Get("Steam", "appId", 0u);
        // Only when asked for: a game may use Steam through a library of its own and have this package for its sign-in alone,
        // and two readers would take each other's messages.
        if (app == 0)
        {
            Say("Project Settings > Steam > App id is not set");
            return;
        }
        switch (Steam.Start(app))
        {
            case SteamStart.Running:
                _running = true;
                _shown.Clear();
                ReadLaunchCommand();
                break;
            case SteamStart.Restarting:
                Log.Info("steam: the game was started outside Steam and starts again through it");
                Session.Quit();
                break;
            default: Say(Steam.Problem ?? "no reason given"); break;
        }
    }

    private void Say(string why)
    {
        if (!_said) Log.Info($"steam: not used: {why}");
        _said = true;
    }

    /// <inheritdoc/>
    public override void Update(SocialStatus? status, bool changed)
    {
        if (!_running) return;
        Steam.Pump();
        if (changed) Show(status);
        SteamStats.Store(Environment.TickCount64 / 1000.0);
    }

    /// <inheritdoc/>
    public override void Flush()
    {
        if (_running) SteamStats.Store(Environment.TickCount64 / 1000.0, now: true);
    }

    /// <inheritdoc/>
    public override void Stop()
    {
        if (!_running) return;
        Flush();
        Show(null);
        _running = false;
    }

    /// <inheritdoc/>
    public override bool CanInvite => _running && Steam.HasOverlay;

    /// <inheritdoc/>
    public override bool Invite()
    {
        if (Joining.SharedAddress is not { } address ||
            !SteamNative.Find("SteamFriends", "ActivateGameOverlayInviteDialogConnectString", out var self, out var f)) return false;
        fixed (byte* text = SteamNative.Utf8(ConnectString(address))) ((delegate* unmanaged[Cdecl]<IntPtr, byte*, void>)f)(self, text);
        return true;
    }

    // ---- what friends see

    /// <summary>What a status is on Steam: keys and texts (rich presence).</summary>
    internal static Dictionary<string, string> Keys(SocialStatus? status, string token)
    {
        var keys = new Dictionary<string, string>(StringComparer.Ordinal);
        if (status is null) return keys;
        string? details = Line(status.Info.Details), state = Line(status.Info.State);
        string? text = details is null ? state : state is null ? details : $"{details} - {state}";
        if (text is not null)
        {
            keys["status"] = Cut(text);
            if (token.Length > 0) keys["steam_display"] = token;
        }
        if (status.JoinAddress is { } address) keys["connect"] = ConnectString(address);
        if (status.PartyId is { } party)
        {
            keys["steam_player_group"] = party;
            if (status.PartySize > 0) keys["steam_player_group_size"] = status.PartySize.ToString();
        }
        return keys;
    }

    private void Show(SocialStatus? status)
    {
        if (!SteamNative.Find("SteamFriends", "SetRichPresence", out var self, out var f)) return;
        var keys = Keys(status, ProjectSettings.Get("Steam", "displayToken", "#Status"));
        foreach (string old in _shown.Keys.Where(k => !keys.ContainsKey(k)).ToArray())
        {
            Set(self, f, old, "");
            _shown.Remove(old);
        }
        foreach (var (key, value) in keys)
        {
            if (_shown.TryGetValue(key, out string? shown) && shown == value) continue;
            Set(self, f, key, value);
            _shown[key] = value;
        }
    }

    private static void Set(IntPtr self, IntPtr f, string key, string value)
    {
        fixed (byte* k = SteamNative.Utf8(key))
        fixed (byte* v = SteamNative.Utf8(value)) ((delegate* unmanaged[Cdecl]<IntPtr, byte*, byte*, byte>)f)(self, k, v);
    }

    private static string? Line(string? text) => string.IsNullOrWhiteSpace(text) ? null : text.Trim();

    /// <summary>At most 255 bytes of UTF-8, whole characters.</summary>
    private static string Cut(string text)
    {
        if (Encoding.UTF8.GetByteCount(text) <= MaxText) return text;
        var cut = new StringBuilder();
        int bytes = 3;  // the "…"
        foreach (var rune in text.EnumerateRunes())
        {
            if ((bytes += rune.Utf8SequenceLength) > MaxText) break;
            cut.Append(rune);
        }
        return cut.Append('…').ToString();
    }

    // ---- joining

    /// <summary>What Steam hands to a friend's game: on its command line when it starts it, else as a message.</summary>
    internal static string ConnectString(string address) => "--connect " + address;

    /// <summary>The address in such a text. It comes from another player: nothing but the address is taken from it.</summary>
    internal static string? AddressIn(string? text)
    {
        if (string.IsNullOrEmpty(text)) return null;
        string[] words = text.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
        for (int i = 0; i + 1 < words.Length; i++)
            if (words[i] is "--connect" or "+connect")
                return JoinAddress.IsValid(words[i + 1]) ? words[i + 1] : null;
        return null;
    }

    /// <summary>A game started by "Join game": usually on the command line, which the engine reads itself; Steam can also keep it back.</summary>
    private static void ReadLaunchCommand()
    {
        if (s_launchRead) return;
        s_launchRead = true;
        if (Session.InEditor || Environment.GetCommandLineArgs().Contains("--connect")) return;
        JoinFrom(LaunchCommand(), 0);
    }

    internal static string? LaunchCommand()
    {
        if (!SteamNative.Find("SteamApps", "GetLaunchCommandLine", out var self, out var f)) return null;
        byte* text = stackalloc byte[1024];
        text[0] = 0;
        ((delegate* unmanaged[Cdecl]<IntPtr, byte*, int, int>)f)(self, text, 1024);
        return SteamNative.Text(text);
    }

    private static void JoinFrom(string? text, ulong friend)
    {
        if (AddressIn(text) is { } address)
            Joining.Raise(new JoinRequest
            {
                Address = address, Platform = "steam",
                FriendId = friend == 0 ? null : friend.ToString(), FriendName = friend == 0 ? null : SteamFriends.NameOf(friend),
            });
        else if (!string.IsNullOrEmpty(text)) Log.Warn("steam: an invitation without an address to join was ignored");
    }

    /// <summary>One message of Steam, on whichever thread reads them.</summary>
    internal static void Received(int id, byte[] data)
    {
        switch (id)
        {
            case OverlayActivated:
                Steam.SetOverlay(data.Length > 0 && data[0] != 0);
                break;
            case JoinRequested:  // GameRichPresenceJoinRequested_t: the friend, then the text of 256 bytes
                JoinFrom(Text(data, 8, 256), Steam.Number64(data, 0));
                break;
            case ServerChangeRequested:  // GameServerChangeRequested_t: "host:port" of 64 bytes, then a password
                if (Text(data, 0, 64) is { Length: > 0 } server) JoinFrom(ConnectString(server), 0);
                break;
            case NewLaunchCommand:
                JoinFrom(LaunchCommand(), 0);
                break;
            case StatsStored when data.Length >= 12 && BitConverter.ToInt32(data, 8) is not 1 and var result:
                Log.Warn($"steam: the statistics were not stored (EResult {result}); 8: a value outside what the partner site allows");
                break;
        }
    }

    private static string Text(byte[] data, int at, int max)
    {
        if (at >= data.Length) return "";
        var bytes = data.AsSpan(at, Math.Min(max, data.Length - at));
        int end = bytes.IndexOf((byte)0);
        return Encoding.UTF8.GetString(end < 0 ? bytes : bytes[..end]);
    }
}

/// <summary>The C# side of package me.steam: what a game build needs beside the game.</summary>
internal sealed class SteamPackage : ManagedPackage
{
    /// <inheritdoc/>
    public override string Id => "me.steam";

    /// <inheritdoc/>
    public override string? HandleRequest(string json) => SteamBuild.Handle(json);
}

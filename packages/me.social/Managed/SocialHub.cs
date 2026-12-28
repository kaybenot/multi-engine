using System.Diagnostics;
using System.Net;
using System.Security.Cryptography;
using System.Text;

namespace MultiEngine.Social;

/// <summary>Where the player plays, as far as joining is concerned (from <see cref="Session"/>; tests write their own).</summary>
internal sealed record SessionView
{
    public SessionMode Mode { get; init; }
    public bool Open { get; init; }
    public string? PlatformAddress { get; init; }
    public string? JoinCode { get; init; }
    public string? PublicAddress { get; init; }
    public string? Address { get; init; }
    public int NetworkPlayers { get; init; }
}

/// <summary>Settings of package me.social (ProjectSettings/Social.json).</summary>
internal sealed record SocialSettings
{
    public bool JoinAutomatically { get; init; } = true;
    public bool ShareIpAddress { get; init; }
    public bool InEditor { get; init; }
    public int MaxFriends { get; init; } = 32;  // Network > Local game (0: no limit)

    public static SocialSettings Read() => new()
    {
        JoinAutomatically = ProjectSettings.Get("Social", "joinAutomatically", true),
        ShareIpAddress = ProjectSettings.Get("Social", "shareIpAddress", false),
        InEditor = ProjectSettings.Get("Social", "inEditor", false),
        MaxFriends = ProjectSettings.Get("Network", "local.maxFriends", 32),
    };
}

/// <summary>Which address friends get (docs/design/steam-and-discord.md).</summary>
internal static class JoinAddress
{
    public const int MaxLength = 256;

    /// <summary>What may be an address: it comes from other players' computers.</summary>
    public static bool IsValid(string? address)
    {
        if (string.IsNullOrEmpty(address) || address.Length > MaxLength || address[0] == '-') return false;
        foreach (char c in address)
            if (!char.IsAsciiLetterOrDigit(c) && ".-_:[]#/%".IndexOf(c) < 0) return false;
        return true;
    }

    /// <summary>The address to share, or null with the reason.</summary>
    public static string? Pick(SessionView view, string? chosen, bool allowed, bool shareIp, out string? problem)
    {
        problem = null;
        if (!allowed) { problem = "the game does not let friends join now (Joining.Allowed)"; return null; }
        if (!string.IsNullOrEmpty(chosen))
        {
            if (IsValid(chosen)) return chosen;
            problem = $"Joining.Address is not an address: \"{chosen}\"";
            return null;
        }
        switch (view.Mode)
        {
            case SessionMode.Local:
                if (!view.Open) { problem = "the game is not open to friends (Session.OpenToNetwork)"; return null; }
                if (IsValid(view.PlatformAddress)) return view.PlatformAddress;
                if (IsValid(view.JoinCode)) return "code:" + view.JoinCode;
                if (view.PublicAddress is null)
                    problem = "no address friends could use is known yet (Steam, a rendezvous service or a router that forwards the port)";
                else if (!shareIp)
                    problem = "only the player's IP address is known, which is not shared (Project Settings > Status and Joining > Share IP addresses)";
                else return view.PublicAddress;
                return null;
            case SessionMode.Remote:
                if (!IsValid(view.Address)) { problem = "the address of the server is not known"; return null; }
                string host = Host(view.Address!, out bool scheme);
                if (scheme) return view.Address;
                if (host.Equals("localhost", StringComparison.OrdinalIgnoreCase)) { problem = "the server runs on this computer"; return null; }
                if (!IPAddress.TryParse(host, out var ip)) return view.Address;
                if (IPAddress.IsLoopback(ip)) { problem = "the server runs on this computer"; return null; }
                if (shareIp) return view.Address;
                problem = "the server has a numeric address, which is not shared (Project Settings > Status and Joining > Share IP addresses)";
                return null;
            default:
                problem = "the player is in no game";
                return null;
        }
    }

    /// <summary>The host of "host:port#key", "[v6]:port" or "ws://host:port/path"; scheme: "code:..." or a platform's address, which has none.</summary>
    private static string Host(string address, out bool scheme)
    {
        scheme = false;
        string text = address.Split('#')[0];
        int slashes = text.IndexOf("://", StringComparison.Ordinal);
        if (slashes >= 0) text = text[(slashes + 3)..].Split('/')[0];
        if (text.StartsWith('[')) return text[1..Math.Max(1, text.IndexOf(']'))];
        int colon = text.IndexOf(':');
        if (colon < 0) return text;
        if (text.IndexOf(':', colon + 1) >= 0) return text;  // an IPv6 address alone
        scheme = slashes < 0 && !ushort.TryParse(text.AsSpan(colon + 1), out _);  // "code:K7QM2X", "steam:7656..."
        return text[..colon];
    }

    /// <summary>The same for everybody with the same address, without telling it.</summary>
    public static string PartyId(string address) =>
        Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes("multi-engine party " + address)))[..32];
}

/// <summary>The platforms, what they show and what came from them. One per process; its frame is the first player's client.</summary>
internal sealed class SocialHub
{
    public static SocialHub Instance { get; } = new();

    private const double AskSeconds = 30;  // as long as Discord shows its own question

    private readonly Lock _lock = new();
    private readonly List<JoinAsk> _asks = [];
    private JoinAsk[] _asksSeen = [];
    private int _newAsks;
    private JoinRequest? _request;
    private bool _announced;
    private string? _saidProblem;
    private readonly DateTimeOffset _started = ProcessStart();
    private readonly List<SocialPlatform> _platforms = [];
    private bool _running;

    public SocialStatus? Status { get; private set; }
    public string? Problem { get; private set; }
    public IReadOnlyList<JoinAsk> Asks => _asksSeen;
    public JoinRequest? Request { get { lock (_lock) return _request; } }
    public IReadOnlyList<SocialPlatform> Platforms => _platforms;

    private static DateTimeOffset ProcessStart()
    {
        try { return Process.GetCurrentProcess().StartTime; }
        catch (Exception ex) when (ex is InvalidOperationException or NotSupportedException or System.ComponentModel.Win32Exception) { return DateTimeOffset.UtcNow; }
    }

    // ---- the platforms

    public void SetPlatforms(IEnumerable<Type> types)
    {
        StopPlatforms();
        _platforms.Clear();
        foreach (var type in types)
        {
            if (type.IsAbstract || !typeof(SocialPlatform).IsAssignableFrom(type)) continue;
            try { _platforms.Add((SocialPlatform)Activator.CreateInstance(type, nonPublic: true)!); }
            catch (Exception ex) when (ex is MissingMethodException or System.Reflection.TargetInvocationException)
            {
                Log.Error($"{type.FullName}: a SocialPlatform needs a constructor without parameters ({(ex.InnerException ?? ex).Message})");
            }
        }
    }

    public void StopPlatforms()
    {
        if (_running) Each(p => p.Stop());
        _running = false;
        Status = null;
    }

    public void ClearPlatforms()
    {
        StopPlatforms();
        _platforms.Clear();
    }

    /// <summary>A platform that fails is reported and left out: a game must not stop because of Steam or Discord.</summary>
    private void Each(Action<SocialPlatform> call)
    {
        for (int i = 0; i < _platforms.Count; i++)
        {
            try { call(_platforms[i]); }
            catch (Exception ex) when (ex is not OutOfMemoryException)
            {
                Log.Error($"{_platforms[i].Id}: {ex}");
                _platforms.RemoveAt(i--);
            }
        }
    }

    // ---- the client

    public void ClientStarted()
    {
        lock (_lock) _announced = false;  // the new client's systems have not heard of a request that waits
        _running = true;
        Each(p => p.Start());
    }

    public void ClientStopped()
    {
        if (_running) Each(p => p.Flush());
    }

    /// <summary>What a frame has to tell the client's systems, and where to connect.</summary>
    public readonly record struct Frame(bool JoinRequested, int JoinAsked, string? Connect);

    public Frame Update(SessionView view, SocialSettings settings, double time)
    {
        SocialStatus? status = null;
        string? problem = null;
        if (Presence.Enabled)
        {
            string? address = JoinAddress.Pick(view, Joining.Address, Joining.Allowed, settings.ShareIpAddress, out problem);
            var info = Presence.Current;
            bool host = view.Mode == SessionMode.Local && view.Open;
            status = new SocialStatus
            {
                Info = info,
                Started = _started,
                JoinAddress = address,
                PartyId = address is null ? null : JoinAddress.PartyId(address),
                PartySize = info.PartySize > 0 ? info.PartySize : host ? 1 + view.NetworkPlayers : 0,
                PartyMax = info.PartyMax > 0 ? info.PartyMax : host && settings.MaxFriends > 0 ? settings.MaxFriends + 1 : 0,
            };
        }
        else problem = "the player turned the status off (Presence.Enabled)";
        // A host who opened the game and is not found: said once per reason. (Not the usual "in no game", "not open".)
        if (view.Mode == SessionMode.Local && view.Open && problem != _saidProblem)
        {
            _saidProblem = problem;
            if (problem is not null && _platforms.Count > 0) Log.Info($"social: friends cannot join from their platform: {problem}");
        }
        Problem = problem;
        bool changed = !Equals(status, Status);
        Status = status;
        Each(p => p.Update(status, changed));
        return Requests(view, settings, time);
    }

    private Frame Requests(SessionView view, SocialSettings settings, double time)
    {
        bool requested = false;
        string? connect = null;
        int asked;
        lock (_lock)
        {
            if (_request is { } request)
            {
                if (request.State == JoinRequest.Answer.Waiting && _announced && settings.JoinAutomatically) request.Accept();
                if (request.State == JoinRequest.Answer.Accepted)
                {
                    // already there (the friend is in the same game, or this is the player's own)
                    if (request.Address == view.Address || request.Address == Status?.JoinAddress) Log.Info("social: already in that game");
                    else connect = request.Address;
                    _request = null;
                }
                else if (request.State == JoinRequest.Answer.Dismissed) _request = null;
                else if (!_announced) requested = _announced = true;
            }
            foreach (var ask in _asks)
                if (ask.Until == 0) ask.Until = time + AskSeconds;
            int removed = _asks.RemoveAll(a => a.Answered || a.Until < time);
            asked = _newAsks;
            _newAsks = 0;
            if (removed > 0 || asked > 0) _asksSeen = [.. _asks];
        }
        return new Frame(requested, asked, connect);
    }

    // ---- from the platforms (any thread)

    public void Raise(JoinRequest request)
    {
        ArgumentNullException.ThrowIfNull(request);
        if (!JoinAddress.IsValid(request.Address))
        {
            Log.Warn($"social: {request.Platform}: a request to join without a usable address was ignored");
            return;
        }
        Log.Info($"social: {request.Platform}: joining {request.FriendName ?? "a friend"}");
        lock (_lock)
        {
            _request = request;  // the newest wins: the player changed their mind
            _announced = false;
        }
    }

    public void Ask(JoinAsk ask)
    {
        ArgumentNullException.ThrowIfNull(ask);
        lock (_lock)
        {
            _asks.Add(ask);
            _newAsks++;
        }
    }

    // ---- invitations

    public bool CanInvite => Status?.JoinAddress is not null && _platforms.Any(p => p.CanInvite);

    public bool Invite() => Status?.JoinAddress is not null && _platforms.Any(p => p.CanInvite && p.Invite());

    /// <summary>For tests: as a new process.</summary>
    internal void Reset()
    {
        ClearPlatforms();
        lock (_lock)
        {
            _asks.Clear();
            _asksSeen = [];
            _newAsks = 0;
            _request = null;
            _announced = false;
        }
        _saidProblem = null;
        Problem = null;
        Presence.Clear();
        Presence.Enabled = true;
        Joining.Allowed = true;
        Joining.Address = null;
    }
}

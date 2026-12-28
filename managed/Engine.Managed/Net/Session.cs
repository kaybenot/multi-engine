using System.Runtime.InteropServices;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>Where this client plays (<see cref="Session.Mode"/>).</summary>
public enum SessionMode
{
    /// <summary>Nowhere yet: the client is offline and its code runs without a server (a main menu, a login screen).</summary>
    None = 0,
    /// <summary>A local game: the server runs inside this game client, reached through memory (Player &gt; Game type singleplayer or both).</summary>
    Local = 1,
    /// <summary>On a server over the network (connected, or connecting).</summary>
    Remote = 2,
}

/// <summary>
/// A local game to start with <see cref="Session.StartLocal"/>: the map players start in and the saved
/// game to continue. Both are optional.
/// </summary>
/// <example>
/// <code>
/// Session.StartLocal(new LocalGame { Map = MapNames.Village });          // a new game on that map
/// Session.StartLocal(new LocalGame { Save = SaveGames.Latest });          // continue the newest saved game
/// </code>
/// </example>
public readonly record struct LocalGame
{
    /// <summary>The map players start in (a name from <c>MapNames</c>); null or empty: the default map (Project Settings &gt; Maps).</summary>
    public string? Map { get; init; }
    /// <summary>The saved game (slot) to load into the server before the player joins; null or empty: a new game.</summary>
    public string? Save { get; init; }
}

/// <summary>
/// Client: where the game is played, decided by the game's own code. A game client of a game with a
/// local server (Project Settings &gt; Player &gt; Game type singleplayer or both) can run the server
/// itself (<see cref="StartLocal"/>); a game with a dedicated server (multiplayer or both) can connect to
/// one (<see cref="Connect"/>). With Player &gt; Start mode <c>auto</c> the engine does one of them when
/// the game starts; with <c>menu</c> the client stays offline (<see cref="SessionMode.None"/>) and the
/// game's menu calls them.
/// </summary>
/// <remarks>
/// <para>Requests are carried out between frames, never while game code runs: the methods return whether
/// the request was taken (false: a warning in the log says why), and <see cref="SessionChanged"/> tells the
/// client's systems when the mode changed.</para>
/// <para>Leaving a game (<see cref="Leave"/>) or losing the connection ends this client's world: the
/// engine starts a new client, offline, whose systems start again (<c>OnStart</c>) with
/// <see cref="Mode"/> = <see cref="SessionMode.None"/>. Going from the menu into a game keeps the client
/// and its systems.</para>
/// <para>The game's code does not change between a local and a networked game: server systems run on the
/// local server, client systems on the client, messages and replication go through memory.
/// Server code can tell them apart with <see cref="ServerNet.IsLocal"/>, and the host from friends who joined with
/// <see cref="ServerNet.IsHost"/>.</para>
/// <para>Play mode in the editor stands in for the built game: Start mode <c>auto</c> puts test clients into
/// the game at once (<see cref="SessionMode.Local"/> for singleplayer, <see cref="SessionMode.Remote"/>
/// otherwise), <c>menu</c> leaves them offline. <see cref="Connect"/> joins the play server (the address is
/// ignored), <see cref="Leave"/> starts that test client again offline while the play server keeps running.</para>
/// <para>Use it from client systems; on the server it throws.</para>
/// </remarks>
/// <example>
/// A main menu (Player &gt; Start mode: menu):
/// <code>
/// public sealed class MainMenuSystem : ClientSystem
/// {
///     public override void OnTick(float dt)
///     {
///         if (Session.Mode != SessionMode.None) return;              // in a game: no menu
///         if (Input.WasPressed(Key.N)) Session.StartLocal(new LocalGame { Map = MapNames.Village });
///         if (Input.WasPressed(Key.J) &amp;&amp; Session.CanConnect) Session.Connect("127.0.0.1:7777");
///     }
///
///     [Handler]
///     void OnSession(in SessionChanged e) =&gt; Log.Info($"now {e.Mode} (was {e.Previous})");
/// }
/// </code>
/// </example>
public static unsafe class Session
{
    /// <summary>Where this client plays now.</summary>
    public static SessionMode Mode => (SessionMode)Native.Api->SessionGetMode(Client());

    /// <summary>True in a local game: the server runs inside this game client.</summary>
    public static bool IsLocal => Mode == SessionMode.Local;

    /// <summary>The game can run the server itself (Player &gt; Game type singleplayer or both).</summary>
    public static bool CanStartLocal => (Native.Api->SessionCaps() & 1) != 0;

    /// <summary>The game can play on a server over the network (Player &gt; Game type multiplayer or both, or singleplayer with Host co-op: a friend's game).</summary>
    public static bool CanConnect => (Native.Api->SessionCaps() & 2) != 0;

    /// <summary>
    /// The player may open their local game to friends (<see cref="OpenToNetwork"/>): Player &gt; Game type both, or
    /// singleplayer with Host co-op. For a menu that shows the button only when it can work. In the editor's play mode it
    /// says what the built game would, while <see cref="OpenToNetwork"/> itself returns false there.
    /// </summary>
    public static bool CanOpenToNetwork => (Native.Api->SessionCaps() & 4) != 0;

    /// <summary>
    /// True for the test clients of the editor's play mode, false in a built game. For a menu that a built game shows
    /// but a test client skips (e.g. the server address: in play mode <see cref="Connect"/> ignores the address).
    /// </summary>
    /// <example>
    /// <code>
    /// if (Session.Mode == SessionMode.None &amp;&amp; Session.InEditor) Session.Connect("");   // straight into the play server
    /// </code>
    /// </example>
    public static bool InEditor => MultiEngine.Editor.EditorApplication.IsEditor;

    /// <summary>
    /// Starts a local game: the server runs in this process with the game's server code and maps, and this
    /// client joins it. From the menu (<see cref="SessionMode.None"/>) the client keeps its systems; from
    /// another game that game ends first.
    /// </summary>
    /// <param name="game">The start map and the saved game to continue (both optional).</param>
    /// <returns>True when the request was taken; false (with a warning in the log) when the game has no local
    /// server, the map does not exist or (play mode) the client is already in a game.</returns>
    /// <example>
    /// <code>
    /// if (Session.CanStartLocal) Session.StartLocal(new LocalGame { Map = MapNames.Village, Save = "slot1" });
    /// </code>
    /// </example>
    public static bool StartLocal(LocalGame game)
    {
        void* client = Client();
        using var map = new Utf8String(game.Map ?? "");
        using var save = new Utf8String(game.Save ?? "");
        byte* error = stackalloc byte[256];
        if (Native.Api->SessionStartLocal(client, map.Ptr, save.Ptr, error, 256) != 0) return true;
        Log.Warn($"Session.StartLocal: {Marshal.PtrToStringUTF8((IntPtr)error)}");
        return false;
    }

    /// <summary>Connects to a game server over the network (a game with a dedicated server: multiplayer or both), or to a friend's game (<see cref="OpenToNetwork"/>; also singleplayer with Host co-op).</summary>
    /// <param name="address">"host" or "host:port" (the port of Project Settings &gt; Network when missing; an IPv6 address
    /// with a port in brackets: "[2001:db8::5]:7777"), optionally followed by
    /// "#" and the server's public key in hex (its server.pub): the client then refuses any other server. "code:K7QM2X":
    /// a friend's game by its <see cref="JoinCode"/> (<see cref="ConnectWithCode"/>). "steam:" and a SteamID: a friend's game
    /// over Steam's network (package me.steam, <see cref="PlatformAddress"/>).</param>
    /// <returns>True when the request was taken; false (with a warning in the log) for a singleplayer game without Host co-op.</returns>
    /// <example>
    /// <code>
    /// Session.Connect("play.example.com:7777");
    /// </code>
    /// </example>
    public static bool Connect(string address)
    {
        void* client = Client();
        using var text = new Utf8String(address);
        byte* error = stackalloc byte[256];
        if (Native.Api->SessionConnect(client, text.Ptr, error, 256) != 0) return true;
        Log.Warn($"Session.Connect: {Marshal.PtrToStringUTF8((IntPtr)error)}");
        return false;
    }

    /// <summary>
    /// Leaves the game: a local game's server stops (after saving the game, see <c>SaveGames</c>), a
    /// connection closes. The client starts again offline (a new world, Mode <see cref="SessionMode.None"/>):
    /// the game's menu.
    /// </summary>
    /// <example>
    /// <code>
    /// if (Input.WasPressed(Key.Q) &amp;&amp; Session.Mode != SessionMode.None) Session.Leave();
    /// </code>
    /// </example>
    public static void Leave() => Native.Api->SessionLeave(Client());

    /// <summary>
    /// Host co-op: opens this player's local game to friends. The local server listens on a UDP port and
    /// friends join it with <see cref="Connect"/> ("host:port") like any server; the game's code does not
    /// change. Without package me.auth players who come over the network are guests, the host keeps the account
    /// <c>local</c>. A friend's game client keeps a random guest id (<c>guest-id.txt</c> next to its prefs) and sends
    /// it when it joins, so the friend has the same account (<c>guest:&lt;hash of the id&gt;</c>) every time: after
    /// joining again (game code keyed by <see cref="MultiEngine.Account.AccountId"/>), and in a saved game the host
    /// loads later (<see cref="ServerSystem.OnPlayerArrived"/>). The same id twice at once is refused.
    /// </summary>
    /// <remarks>
    /// <para>Needs a local game (<see cref="SessionMode.Local"/>) and Player &gt; Game type <c>both</c>, or
    /// <c>singleplayer</c> with Player &gt; Host co-op (<see cref="CanOpenToNetwork"/>; friends join with
    /// <see cref="Connect"/>). The friends' players stay until <see cref="CloseToNetwork"/> or the host
    /// leaves the game (they are disconnected then). <see cref="ServerNet.IsLocal"/> stays true;
    /// server code tells the host from friends with <see cref="ServerNet.IsHost"/>. Only the host may pause unless
    /// <see cref="GlobalSystem.OnPauseRequested"/> decides otherwise.</para>
    /// <para>Friends on the same network join with the host's address. Over the internet the router must let them
    /// in: the engine asks it to forward the port (Project Settings &gt; Network &gt; Local game, NAT-PMP or UPnP;
    /// <see cref="PublicAddress"/> shows the result), and with a rendezvous service set there the game gets a
    /// <see cref="JoinCode"/> that friends join with (<see cref="ConnectWithCode"/>): both routers are punched through,
    /// or the service relays the game when they cannot be. In the editor's play mode it returns false: test clients
    /// join the play server anyway.</para>
    /// </remarks>
    /// <param name="port">The UDP port; 0: Project Settings &gt; Network &gt; port.</param>
    /// <returns>True when the game is open (or already was); false with a warning in the log (not a local
    /// game, host co-op is off, the port is taken).</returns>
    /// <example>
    /// <code>
    /// if (Input.WasPressed(Key.O) &amp;&amp; Session.IsLocal)
    ///     if (Session.IsOpenToNetwork) Session.CloseToNetwork(); else Session.OpenToNetwork();
    /// </code>
    /// </example>
    public static bool OpenToNetwork(ushort port = 0)
    {
        void* client = Client();
        byte* error = stackalloc byte[256];
        if (Native.Api->SessionOpenToNetwork(client, port, error, 256) != 0) return true;
        Log.Warn($"Session.OpenToNetwork: {Marshal.PtrToStringUTF8((IntPtr)error)}");
        return false;
    }

    /// <summary>Host co-op: stops taking players over the network and disconnects the ones who came that way; the local game goes on.</summary>
    public static void CloseToNetwork() => Native.Api->SessionCloseToNetwork(Client());

    /// <summary>True while this client's local game takes players over the network (<see cref="OpenToNetwork"/>).</summary>
    public static bool IsOpenToNetwork => Native.Api->SessionOpenToNetworkActive(Client()) != 0;

    /// <summary>
    /// Host co-op: the address the internet sees the game opened to friends at ("203.0.113.5:7777"), from the router
    /// (port forwarding asked for by the engine) or from the rendezvous service. Null while it is not known: the game is
    /// not open, or the answer has not come yet (it takes up to a few seconds after <see cref="OpenToNetwork"/>).
    /// </summary>
    /// <remarks>Behind a router that the engine could not ask to forward the port, friends may not reach this address
    /// directly: give them the <see cref="JoinCode"/> instead.</remarks>
    public static string? PublicAddress => Reach(0);

    /// <summary>
    /// Host co-op over the internet: the code friends join this game with (<see cref="ConnectWithCode"/>), e.g.
    /// "K7QM2X". Only with Project Settings &gt; Network &gt; Local game &gt; Rendezvous service set; null while the game
    /// is not open or the service has not answered yet.
    /// </summary>
    /// <example>
    /// <code>
    /// if (Session.IsOpenToNetwork &amp;&amp; Session.JoinCode is string code) inviteLabel.Text = $"Code: {code}";
    /// </code>
    /// </example>
    public static string? JoinCode => Reach(1);

    /// <summary>
    /// Host co-op: the address friends join this game with (<see cref="Connect"/>) over the network of a platform the player
    /// is signed in to, e.g. "steam:76561197960287930" (package me.steam): no open port, no address of the player's home.
    /// Null while the game is not open, or without such a package or platform.
    /// </summary>
    /// <remarks>Package me.social gives it to friends through the platform's own "Join game" and invitations.</remarks>
    public static string? PlatformAddress => Reach(2);

    /// <summary>
    /// The address this client plays at while <see cref="Mode"/> is <see cref="SessionMode.Remote"/> (what
    /// <see cref="Connect"/> was given, or the server's address from client.json); null anywhere else and in the editor's play mode.
    /// </summary>
    public static string? Address => Reach(3);

    /// <summary>Host co-op: how many players came to this player's game over the network (0 while it is not open).</summary>
    /// <example>
    /// <code>
    /// friendsLabel.Text = $"{1 + Session.NetworkPlayers} playing";
    /// </code>
    /// </example>
    public static int NetworkPlayers => int.TryParse(Reach(4), out int players) ? players : 0;

    /// <summary>
    /// Joins a friend's game by its <see cref="JoinCode"/> through the rendezvous service of Project Settings &gt;
    /// Network &gt; Local game: a direct path through both routers when they allow one, else through the service's
    /// relay. The same as <c>Connect("code:" + code)</c>; when it fails, the reason is in the log and the client tries again
    /// like after any lost connection (<see cref="Leave"/> stops it).
    /// </summary>
    /// <param name="code">The host's code; case, spaces and dashes do not matter.</param>
    /// <returns>True when the request was taken (as <see cref="Connect"/>).</returns>
    /// <example>
    /// <code>
    /// Session.ConnectWithCode(codeField.Text);
    /// </code>
    /// </example>
    public static bool ConnectWithCode(string code) => Connect("code:" + code);

    static string? Reach(int what)
    {
        byte* buffer = stackalloc byte[512];
        uint length = Native.Api->SessionNetworkReach(Client(), what, buffer, 512);
        return length == 0 ? null : Marshal.PtrToStringUTF8((IntPtr)buffer);
    }

    /// <summary>
    /// Asks the server to pause (or resume) the game. The game's code decides
    /// (<see cref="GlobalSystem.OnPauseRequested"/>); without an answer the server agrees for the host of a local game
    /// and refuses everyone else (friends who joined it, players of a dedicated server): the others play on.
    /// <see cref="ClientNet.ServerPaused"/> shows the result.
    /// </summary>
    /// <param name="paused">True: pause; false: resume.</param>
    /// <example>
    /// <code>
    /// if (Input.WasPressed(Key.P)) Session.RequestPause(!Net.ServerPaused);
    /// </code>
    /// </example>
    public static void RequestPause(bool paused) => Native.Api->ClientRequestPause(Client(), paused ? 1 : 0);

    /// <summary>
    /// Closes the game (a main menu's Quit): the game client ends after this frame (save a local game first if
    /// it should be kept). In the editor's play mode it is only noted in the console.
    /// </summary>
    public static void Quit() => Native.Api->SessionQuit();

    /// <summary>
    /// Closes the game and starts it again with the same command line, for settings that apply only at start
    /// (e.g. the graphics API: <c>GraphicsSettings.SetApi</c>). Save first what should be kept. In the editor's
    /// play mode and on a dedicated server it is only noted in the console. Returns false when the new
    /// process could not be started (the game keeps running then).
    /// </summary>
    /// <example>
    /// <code>
    /// GraphicsSettings.SetApi(Prefs, GraphicsApi.WebGPU);
    /// Session.Restart();
    /// </code>
    /// </example>
    public static bool Restart()
    {
        if (EngineEnvironment.Role != EngineRole.Client)
        {
            Log.Info("Session.Restart: only a game client restarts (play mode and servers keep running)");
            return false;
        }
        string? exe = Environment.ProcessPath;
        if (string.IsNullOrEmpty(exe)) return false;
        try
        {
            var start = new System.Diagnostics.ProcessStartInfo(exe) { UseShellExecute = false, WorkingDirectory = Environment.CurrentDirectory };
            foreach (string arg in Environment.GetCommandLineArgs().Skip(1)) start.ArgumentList.Add(arg);
            if (System.Diagnostics.Process.Start(start) is null) return false;
        }
        catch (Exception ex) when (ex is System.ComponentModel.Win32Exception or InvalidOperationException or IOException)
        {
            Log.Warn($"Session.Restart: cannot start {exe}: {ex.Message}");
            return false;
        }
        Quit();
        return true;
    }

    private static void* Client()
    {
        if (WorldContext.Current is not ClientContext client)
            throw new InvalidOperationException("Session is for client systems (the server's code runs where the client put it)");
        return (void*)client.NativeHost;
    }
}

/// <summary>
/// Client: <see cref="Session.Mode"/> changed, e.g. the menu started a local game or connected. Sent to
/// the client's own systems at the start of the frame that sees the change.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnSession(in SessionChanged e)
/// {
///     menuVisible = e.Mode == SessionMode.None;
/// }
/// </code>
/// </example>
[Event("MultiEngine.SessionChanged")]
public partial struct SessionChanged : IEvent
{
    /// <summary>Where the client plays now.</summary>
    public SessionMode Mode;
    /// <summary>Where it played before.</summary>
    public SessionMode Previous;
}

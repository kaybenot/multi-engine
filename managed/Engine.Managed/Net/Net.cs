using System.Numerics;
using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>Server-side networking: send messages, choose what each player "sees".</summary>
public sealed unsafe class ServerNet
{
    private readonly void* _server;
    private readonly World _world;

    internal ServerNet(void* server, World world)
    {
        _server = server;
        _world = world;
    }

    /// <summary>Current server tick (advances by 1 every 1/tickRate seconds).</summary>
    public uint Tick => Native.Api->ServerTick(_server);

    /// <summary>
    /// True when this server runs inside a game client: a local game (Project Settings &gt; Player &gt; Game type
    /// singleplayer or both, <see cref="Session.StartLocal"/>). False on a dedicated server. In the editor's play
    /// mode it follows the game type: true for singleplayer, false for multiplayer (play mode stands in for the
    /// dedicated server), for both as the last <see cref="Session"/> request of a test client (true while one of them
    /// plays a local game).
    /// </summary>
    /// <remarks>
    /// It is about the server, not about a player: while the game is open to friends (<see cref="Session.OpenToNetwork"/>)
    /// it is true whoever sent a message. What only the player at this computer may do (cheats, saving, pausing) asks
    /// <see cref="IsHost"/>.
    /// </remarks>
    /// <example>
    /// <code>
    /// if (!Net.IsLocal) SaveToDatabase(player);   // a dedicated server; a local game is saved into its slot
    /// </code>
    /// </example>
    public bool IsLocal => Native.Api->ProcessIsLocal(Native.Api->ServerProcess(_server)) != 0;

    /// <summary>
    /// True for the host: the player at the computer this local game runs on. False for friends who joined it over the
    /// network (<see cref="Session.OpenToNetwork"/>) and for everyone on a dedicated server, so it needs no
    /// <see cref="IsLocal"/> check next to it.
    /// </summary>
    /// <remarks>
    /// It follows from how the player is connected, not from their account, so a client cannot fake it. It still answers
    /// for a player in <see cref="ServerSystem.OnPlayerDisconnected"/>. In the editor's play mode the host is the first
    /// test client that starts a local game; the others stand in for friends.
    /// </remarks>
    /// <param name="player">Who to ask about, e.g. the sender of a message.</param>
    /// <returns>True for the host of a local game.</returns>
    /// <example>
    /// <code>
    /// [Handler]
    /// void OnCheat(Player from, GiveGoldRequest msg)
    /// {
    ///     if (!Net.IsHost(from)) return;           // cheats only for the host, not for friends in their game
    ///     World.Get&lt;Wallet&gt;(Net.CharacterOf(from)).Gold += msg.Amount;
    /// }
    /// </code>
    /// </example>
    public bool IsHost(Player player) => Native.Api->ProcessIsHost(Native.Api->ServerProcess(_server), player.Id) != 0;

    /// <summary>Sends a [ClientRpc] message to one player.</summary>
    /// <param name="to">The receiving player.</param>
    /// <param name="message">The message; its [ClientRpc] attribute decides reliable or not.</param>
    /// <exception cref="InvalidOperationException">The message is a [ServerRpc] (analyzer rule ME103 catches this while typing).</exception>
    /// <example>
    /// <code>
    /// Net.Send(from, new ChatLine("Welcome!"));
    /// </code>
    /// </example>
    public void Send<T>(Player to, T message) where T : IRpcMessage<T>
    {
        RpcChecks.Expect<T>(RpcDirection.ToClient);
        var w = new NetWriter(64);
        try
        {
            message.Write(ref w);
            fixed (byte* p = w.WrittenSpan)
                Native.Api->ServerSend(_server, to.Id, T.RpcId, p, (uint)w.Length, T.RpcReliable ? 1 : 0);
        }
        finally { w.Dispose(); }
    }

    /// <summary>To every player that currently sees <paramref name="center"/> (interest management).</summary>
    /// <param name="center">The entity the message is about (players that don't see it don't get it).</param>
    /// <param name="message">A [ClientRpc] message.</param>
    public void SendNearby<T>(EntityId center, T message) where T : IRpcMessage<T>
    {
        RpcChecks.Expect<T>(RpcDirection.ToClient);
        var w = new NetWriter(64);
        try
        {
            message.Write(ref w);
            fixed (byte* p = w.WrittenSpan)
                Native.Api->ServerSendNearby(_server, center.Value, T.RpcId, p, (uint)w.Length, T.RpcReliable ? 1 : 0);
        }
        finally { w.Dispose(); }
    }

    /// <summary>To every player whose viewer (<see cref="SetViewer"/>, usually their character) is within
    /// <paramref name="radius"/> meters of a position, measured on the ground plane like the interest management.
    /// Players without a viewer get it too: they see everything. For things that happen at a place and are no
    /// entity: a sound, an effect.</summary>
    /// <param name="position">Where it happens (world space).</param>
    /// <param name="radius">Meters; 0 or less = the map's interest radius (what players see entities within).</param>
    /// <param name="message">A [ClientRpc] message.</param>
    /// <example>
    /// <code>
    /// Net.SendAround(explosion, 80f, new ScreenShake(0.6f));
    /// </code>
    /// </example>
    public void SendAround<T>(WorldPosition position, float radius, T message) where T : IRpcMessage<T>
    {
        RpcChecks.Expect<T>(RpcDirection.ToClient);
        var w = new NetWriter(64);
        try
        {
            message.Write(ref w);
            float* xyz = (float*)&position;
            fixed (byte* p = w.WrittenSpan)
                Native.Api->ServerSendAround(_server, xyz, radius, T.RpcId, p, (uint)w.Length, T.RpcReliable ? 1 : 0);
        }
        finally { w.Dispose(); }
    }

    /// <summary>Sends a [ClientRpc] message to every player in this map instance (every player of the game: <see cref="GlobalNet"/>).</summary>
    /// <param name="message">A [ClientRpc] message.</param>
    public void Broadcast<T>(T message) where T : IRpcMessage<T>
    {
        RpcChecks.Expect<T>(RpcDirection.ToClient);
        var w = new NetWriter(64);
        try
        {
            message.Write(ref w);
            fixed (byte* p = w.WrittenSpan)
                Native.Api->ServerBroadcast(_server, T.RpcId, p, (uint)w.Length, T.RpcReliable ? 1 : 0);
        }
        finally { w.Dispose(); }
    }

    /// <summary>The entity whose position decides what this player sees (usually their character).</summary>
    public void SetViewer(Player player, EntityId entity) => Native.Api->ServerSetViewer(_server, player.Id, entity.Value);
    /// <summary>The entity set with <see cref="SetViewer"/> (EntityId.None if none).</summary>
    public EntityId ViewerOf(Player player) => new(Native.Api->ServerViewerOf(_server, player.Id));

    /// <summary>
    /// The player's character: the entity they own (<see cref="World.SetOwner"/>) with a CharacterController
    /// (package me.physics), the one the engine moves with their input. An invalid id when they have none.
    /// </summary>
    /// <param name="player">Whose character.</param>
    /// <returns>The entity, or an invalid id.</returns>
    /// <example>
    /// <code>
    /// [Handler] void OnHeal(Player from, Heal msg) { var self = Net.CharacterOf(from); if (World.IsAlive(self)) ... }
    /// </code>
    /// </example>
    public EntityId CharacterOf(Player player) => _world.CharacterOf(player);

    /// <summary>Disconnects a player.</summary>
    /// <param name="player">Who.</param>
    /// <param name="reason">Shown to the player and logged.</param>
    public void Kick(Player player, string reason)
    {
        using var text = new Utf8String(reason);
        Native.Api->ServerKick(_server, player.Id, text.Ptr);
    }

    /// <summary>
    /// Changes something a player should not see, behind their loading screen: fast travel within a map, a house rebuilt around
    /// them. Waits until the screen covers their picture, runs <paramref name="work"/>, and lets the screen go once the player's
    /// client has the state of that moment and everything around the place where they are then.
    /// </summary>
    /// <remarks>Everybody else plays on: keep the work in pieces (<see cref="Work.Yield"/>). A client that does not answer holds
    /// nobody up (Project Settings &gt; Player &gt; Loading screen &gt; Answer timeout). To another map: <see cref="Maps.Transfer"/>,
    /// which shows the screen by itself.</remarks>
    /// <param name="player">Whose screen: a player of this map instance.</param>
    /// <param name="text">What happens now ("@key": from the game's texts, in the player's language).</param>
    /// <param name="work">The work; it says how far it is with <see cref="LoadingHold.Progress"/>.</param>
    /// <returns>A task that ends with the work.</returns>
    /// <example>
    /// <code>
    /// await Net.LoadingScreen(player, "@loading.travel", async load =&gt;
    /// {
    ///     await PrepareVillage(load);
    ///     World.Get&lt;Transform&gt;(Net.CharacterOf(player)).Position = village;
    /// });
    /// </code>
    /// </example>
    public Task LoadingScreen(Player player, string text, Func<LoadingHold, Task> work)
    {
        ArgumentNullException.ThrowIfNull(work);
        return LoadingWork.Behind(HoldLoadingScreen(player, text), work);
    }

    /// <summary>As <see cref="LoadingScreen(Player, string, Func{LoadingHold, Task})"/>, for work without waiting: moving a player.</summary>
    /// <param name="player">Whose screen: a player of this map instance.</param>
    /// <param name="text">What happens now ("@key": from the game's texts, in the player's language).</param>
    /// <param name="work">The work.</param>
    /// <returns>A task that ends with the work.</returns>
    /// <example>
    /// <code>
    /// await Net.LoadingScreen(player, "@loading.travel", _ =&gt; World.Get&lt;Transform&gt;(self).Position = village);
    /// </code>
    /// </example>
    public Task LoadingScreen(Player player, string text, Action<LoadingHold> work)
    {
        ArgumentNullException.ThrowIfNull(work);
        return LoadingScreen(player, text, load =>
        {
            work(load);
            return Task.CompletedTask;
        });
    }

    /// <summary>Shows a player's loading screen until the returned hold is disposed.</summary>
    /// <param name="player">Whose: a player of this map instance. When they leave it, the hold is over for them.</param>
    /// <param name="text">What happens now ("@key": from the game's texts, in the player's language).</param>
    /// <returns>The hold. The engine ends it when this instance ends or its code is reloaded.</returns>
    /// <exception cref="ArgumentException">No player.</exception>
    public LoadingHold HoldLoadingScreen(Player player, string text = "")
    {
        if (!player.IsValid) throw new ArgumentException("whose loading screen? This player is nobody", nameof(player));
        return Hold(player.Id, text);
    }

    /// <summary>
    /// Shows the loading screen of everybody in this map instance, and of everybody who comes while it is up: a level that is
    /// generated in OnStart, the next round.
    /// </summary>
    /// <param name="text">What happens now ("@key": from the game's texts, in each player's language).</param>
    /// <returns>The hold. The engine ends it when this instance ends or its code is reloaded.</returns>
    /// <example>
    /// <code>
    /// public override async void OnStart()
    /// {
    ///     using var load = Net.HoldLoadingScreen("@loading.level");
    ///     await Generate(load);     // in pieces: await Work.Yield()
    /// }
    /// </code>
    /// </example>
    public LoadingHold HoldLoadingScreen(string text = "") => Hold(0, text);

    /// <summary>
    /// The player does not see the game now: their loading screen is up. True from the moment they enter this instance until
    /// their client says that it is gone (then <see cref="PlayerLoaded"/> comes), or the project's time limit has passed.
    /// </summary>
    /// <param name="player">Who. False for a player who is not in this instance.</param>
    /// <example>
    /// <code>
    /// if (Net.IsLoading(target)) return;   // nobody is hurt behind a loading screen
    /// </code>
    /// </example>
    public bool IsLoading(Player player) => Native.Api->ServerIsLoading(_server, player.Id) != 0;

    private LoadingHold Hold(uint player, string text)
    {
        using var t = new Utf8String(text ?? "");
        return new LoadingHold((nint)_server, server: true, Native.Api->ServerLoadingBegin(_server, player, t.Ptr), text ?? "");
    }
}

/// <summary>
/// Networking of global game code (<see cref="GlobalSystem"/>): messages to players wherever they are (in any map
/// instance, or between two), and the list of players.
/// </summary>
public sealed unsafe class GlobalNet
{
    private readonly void* _process;

    internal GlobalNet(void* process) { _process = process; }

    /// <summary>True when this server runs inside a game client: a local game (see <see cref="ServerNet.IsLocal"/>).</summary>
    /// <example>
    /// <code>
    /// if (!Net.IsLocal) LoadSeason();   // only a dedicated server runs seasons
    /// </code>
    /// </example>
    public bool IsLocal => Native.Api->ProcessIsLocal(_process) != 0;

    /// <summary>True for the host of a local game, false for friends who joined it and for everyone on a dedicated
    /// server (see <see cref="ServerNet.IsHost"/>).</summary>
    /// <param name="player">Who to ask about, e.g. the sender of a message.</param>
    /// <returns>True for the host of a local game.</returns>
    /// <example>
    /// <code>
    /// if (!Net.IsHost(from)) RateLimit(from);   // anti-spam for everyone but the host
    /// </code>
    /// </example>
    public bool IsHost(Player player) => Native.Api->ProcessIsHost(_process, player.Id) != 0;

    /// <summary>Every player in the game (any map, or on the way to one), by id.</summary>
    public Player[] Players
    {
        get
        {
            uint count = Native.Api->ProcessPlayers(_process, null, 0);
            var ids = new uint[count];
            fixed (uint* p = ids) count = Math.Min(count, Native.Api->ProcessPlayers(_process, p, count));
            var players = new Player[count];
            for (int i = 0; i < count; ++i) players[i] = new Player(ids[i]);
            return players;
        }
    }

    /// <summary>Sends a [ClientRpc] message to one player, whichever map they are in.</summary>
    /// <param name="to">The receiving player.</param>
    /// <param name="message">The message; its [ClientRpc] attribute decides reliable or not.</param>
    public void Send<T>(Player to, T message) where T : IRpcMessage<T>
    {
        RpcChecks.Expect<T>(RpcDirection.ToClient);
        var w = new NetWriter(64);
        try
        {
            message.Write(ref w);
            fixed (byte* p = w.WrittenSpan)
                Native.Api->ProcessSend(_process, to.Id, T.RpcId, p, (uint)w.Length, T.RpcReliable ? 1 : 0);
        }
        finally { w.Dispose(); }
    }

    /// <summary>Sends a [ClientRpc] message to every player of the game.</summary>
    /// <param name="message">A [ClientRpc] message.</param>
    public void Broadcast<T>(T message) where T : IRpcMessage<T>
    {
        foreach (var player in Players) Send(player, message);
    }

    /// <summary>Disconnects a player.</summary>
    /// <param name="player">Who.</param>
    /// <param name="reason">Shown to the player and logged.</param>
    public void Kick(Player player, string reason)
    {
        using var text = new Utf8String(reason);
        Native.Api->ProcessKick(_process, player.Id, text.Ptr);
    }
}

/// <summary>Client-side networking.</summary>
public sealed unsafe class ClientNet
{
    private readonly void* _client;
    private readonly World _world;

    internal ClientNet(void* client, World world)
    {
        _client = client;
        _world = world;
    }

    /// <summary>This client, as the server knows it. Invalid until connected.</summary>
    public Player Self => new(Native.Api->ClientId(_client));

    /// <summary>
    /// The server is paused (<see cref="Simulation.Paused"/>): its world stands still, so do the interpolated
    /// entities here and the own character. This client's code keeps running: show a pause menu.
    /// </summary>
    /// <example>
    /// <code>
    /// if (Net.ServerPaused) Ui.Show(pauseMenu); else Ui.Hide(pauseMenu);
    /// </code>
    /// </example>
    public bool ServerPaused => Native.Api->ClientServerPaused(_client) != 0;

    /// <summary>
    /// Round trip to the server in milliseconds (a ping for a debug overlay): from sending a movement command to
    /// the server confirming it, smoothed. 0 until measured (it needs this client's own character).
    /// </summary>
    public float RoundTripMs => Native.Api->ClientRoundTripMs(_client);

    /// <summary>True if the server gave this client ownership of the entity (e.g. its own character).</summary>
    public bool IsMine(EntityId entity) => Self.IsValid && _world.OwnerOf(entity) == Self;

    /// <summary>
    /// This client's character: the entity it owns with a CharacterController (package me.physics), the
    /// one the engine predicts. An invalid id until the server has given it one.
    /// </summary>
    /// <example>
    /// <code>
    /// var me = Net.OwnCharacter;
    /// if (World.IsAlive(me)) camera.LookAt(World.Get&lt;Transform&gt;(me).Position);
    /// </code>
    /// </example>
    public EntityId OwnCharacter => _world.CharacterOf(Self);

    /// <summary>
    /// Leaves the server (e.g. signing out: <c>Auth.LogoutAsync</c>). A game client starts again offline a few
    /// seconds later (its login screen); a test client of play mode stays disconnected.
    /// </summary>
    public void Disconnect() => Native.Api->ClientDisconnect(_client);

    /// <summary>
    /// Where the player wants to walk: a direction on the ground (world space, length 0..1) and
    /// whether to jump. Call it every frame. The engine moves your CharacterController right away
    /// (prediction, no waiting for the server) and sends the same input to the server, which
    /// corrects the character if the result differs (blocked, pushed, teleported).
    /// </summary>
    public void SetMoveIntent(Vector3 direction, bool jump = false) =>
        Native.Api->ClientSetMoveIntent(_client, direction.X, direction.Z, jump ? 1 : 0, 0, 0f);

    /// <summary>
    /// Like <see cref="SetMoveIntent(Vector3, bool)"/>, and the character faces <paramref name="facingYaw"/> instead of
    /// the direction it walks: strafing around a target, walking backwards while aiming. The facing travels with every
    /// movement command, so the server turns the character the same way the prediction did (no correction). Turning
    /// speed is the game's: pass a yaw that approaches the wanted one a little every frame for a gradual turn. Keep
    /// that yaw in a component of your own and step it from its own last value: the character's
    /// <see cref="Transform.Yaw"/> changes only once per movement step (60 per second) and is drawn interpolated, so
    /// stepping from it every frame turns slower than meant, the more so the higher the frame rate.
    /// </summary>
    /// <param name="direction">Where to walk: a direction on the ground (world space, length 0..1).</param>
    /// <param name="jump">Jump in the next step.</param>
    /// <param name="facingYaw">The yaw to face, in radians (see <see cref="Transform.Yaw"/>: 0 faces -Z).</param>
    /// <example>
    /// <code>
    /// var toTarget = targetPos - myPos;
    /// Net.SetMoveIntent(move, jump, MathF.Atan2(-toTarget.X, -toTarget.Z));   // strafe, facing the target
    /// </code>
    /// </example>
    public void SetMoveIntent(Vector3 direction, bool jump, float facingYaw) =>
        Native.Api->ClientSetMoveIntent(_client, direction.X, direction.Z, jump ? 1 : 0, 1, facingYaw);

    /// <summary>Sends a [ServerRpc] message to the server.</summary>
    /// <param name="message">The message; its [ServerRpc] attribute decides reliable or not.</param>
    /// <exception cref="InvalidOperationException">The message is a [ClientRpc] (analyzer rule ME103 catches this while typing).</exception>
    /// <example>
    /// <code>
    /// if (Input.WasPressed(Key.E)) Net.Send(new Interact(target));
    /// </code>
    /// </example>
    public void Send<T>(T message) where T : IRpcMessage<T>
    {
        RpcChecks.Expect<T>(RpcDirection.ToServer);
        var w = new NetWriter(64);
        try
        {
            message.Write(ref w);
            fixed (byte* p = w.WrittenSpan)
                Native.Api->ClientSend(_client, T.RpcId, p, (uint)w.Length, T.RpcReliable ? 1 : 0);
        }
        finally { w.Dispose(); }
    }

    /// <summary>Smoothed position and heading for rendering (slightly in the past, interpolated between server updates).</summary>
    /// <param name="entity">An entity this client knows.</param>
    /// <param name="position">Its interpolated position.</param>
    /// <param name="yaw">Its interpolated heading (radians, see <see cref="Transform.Yaw"/>).</param>
    /// <returns>False when the entity has no Transform here.</returns>
    public bool TryGetInterpolated(EntityId entity, out WorldPosition position, out float yaw)
    {
        bool ok = TryGetInterpolated(entity, out Transform transform);
        position = transform.Position;
        yaw = ok ? transform.Yaw : 0f;
        return ok;
    }

    /// <summary>Smoothed transform for rendering (slightly in the past): position and rotation (slerp) interpolated between server updates.</summary>
    /// <param name="entity">An entity this client knows.</param>
    /// <param name="transform">Its interpolated transform (the scale is the newest one).</param>
    /// <returns>False when the entity has no Transform here.</returns>
    public bool TryGetInterpolated(EntityId entity, out Transform transform)
    {
        WorldPosition position;
        float* rot = stackalloc float[4];
        transform = new Transform();
        if (Native.Api->ClientSampleTransform(_client, entity.Value, (float*)&position, rot) == 0) return false;
        if (_world.TryGet<Transform>(entity, out var current)) transform.Scale = current.Scale;
        transform.Position = position;
        transform.Rotation = new Quaternion(rot[0], rot[1], rot[2], rot[3]);
        return true;
    }
}

internal static class RpcChecks
{
    public static void Expect<T>(RpcDirection direction) where T : IRpcMessage<T>
    {
        if (T.RpcDirection != direction)
            throw new InvalidOperationException(
                $"{T.RpcName} is a {(T.RpcDirection == RpcDirection.ToServer ? "[ServerRpc] (client -> server)" : "[ClientRpc] (server -> client)")} message");
    }
}

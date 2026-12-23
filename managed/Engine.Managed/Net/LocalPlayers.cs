using System.Runtime.InteropServices;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>How the screen is divided between its players (<see cref="LocalPlayers.Layout"/>).</summary>
public enum SplitScreenLayout
{
    /// <summary>Two players next to each other; with more, a grid at least as wide as it is high.</summary>
    SideBySide = 0,
    /// <summary>Two players above each other; with more, a grid at least as high as it is wide.</summary>
    Stacked = 1,
}

/// <summary>A part of the screen, 0..1 from the top-left corner. Without width or height nothing is drawn.</summary>
/// <param name="X">The left edge.</param>
/// <param name="Y">The top edge.</param>
/// <param name="Width">The width.</param>
/// <param name="Height">The height.</param>
public readonly record struct ScreenPart(float X, float Y, float Width, float Height)
{
    /// <summary>The whole screen.</summary>
    public static ScreenPart Full => new(0, 0, 1, 1);
    /// <summary>No part: the player plays without a picture of their own, e.g. when one camera shows everybody.</summary>
    public static ScreenPart None => default;
}

/// <summary>Where a player of this screen is (<see cref="LocalPlayer.State"/>).</summary>
public enum LocalPlayerState
{
    /// <summary>No client now: the game has not started, or the next attempt to connect has not.</summary>
    Waiting = 0,
    /// <summary>Their client is offline: the menu, or package me.auth waits for them to sign in.</summary>
    Offline = 1,
    /// <summary>On the way into the game.</summary>
    Connecting = 2,
    /// <summary>In the game: <see cref="LocalPlayer.Player"/> is set.</summary>
    Connected = 3,
}

/// <summary>One of the people on this screen (<see cref="LocalPlayers"/>).</summary>
/// <remarks>It names a player, it does not hold them: every member asks the engine. After the player left, the values
/// are the defaults and setting them does nothing.</remarks>
public readonly unsafe struct LocalPlayer : IEquatable<LocalPlayer>
{
    /// <summary><see cref="Gamepad"/>: every gamepad no other player of this screen has (the first player's default).</summary>
    public const int AnyGamepad = -1;
    /// <summary><see cref="Gamepad"/>: none.</summary>
    public const int NoGamepad = -2;

    internal LocalPlayer(int number) => Number = number;

    /// <summary>0 for the first player. The others get the lowest free number and keep it when somebody leaves.</summary>
    public int Number { get; }

    /// <summary>True for the first player, whose client runs the menu and leads the screen from game to game.</summary>
    public bool IsFirst => Number == 0;

    /// <summary>True while they are on this screen.</summary>
    public bool Exists => TryRead(out _);

    /// <summary>True for the player whose client runs this code.</summary>
    public bool IsMe => Number == LocalPlayers.Me.Number;

    /// <summary>Where their client is.</summary>
    public LocalPlayerState State => TryRead(out var p) ? (LocalPlayerState)p.State : LocalPlayerState.Waiting;

    /// <summary>Who they are on the server, <see cref="MultiEngine.Player.None"/> until they are in the game.</summary>
    public Player Player => TryRead(out var p) ? new Player(p.Client) : Player.None;

    /// <summary>
    /// Their gamepad: a slot of the first player's <see cref="Input.Gamepad(int)"/>, <see cref="AnyGamepad"/> or
    /// <see cref="NoGamepad"/>. Their own code reads it as the only gamepad there is.
    /// </summary>
    public int Gamepad
    {
        get => TryRead(out var p) ? p.Gamepad : NoGamepad;
        set
        {
            if (!TryRead(out var p)) return;
            p.Gamepad = value;
            Write(p);
        }
    }

    /// <summary>
    /// Whether they play with the keyboard, the mouse and the touch screen (the first player's default). Two players may
    /// both have them, e.g. one on WASD and one on the arrows.
    /// </summary>
    public bool KeyboardAndMouse
    {
        get => TryRead(out var p) && p.KeyboardAndMouse != 0;
        set
        {
            if (!TryRead(out var p)) return;
            p.KeyboardAndMouse = value ? 1 : 0;
            Write(p);
        }
    }

    /// <summary>
    /// Their part of the screen now. Set it to place the player yourself (<see cref="LocalPlayers.Layout"/> divides the
    /// whole screen between the others); <see cref="ResetView"/> gives them back to the layout.
    /// </summary>
    public ScreenPart View
    {
        get => TryRead(out var p) ? new ScreenPart(p.X, p.Y, p.Width, p.Height) : ScreenPart.None;
        set
        {
            if (!TryRead(out var p)) return;
            (p.X, p.Y, p.Width, p.Height) = (value.X, value.Y, value.Width, value.Height);
            p.CustomView = 1;
            Write(p);
        }
    }

    /// <summary>The layout places them again (after <see cref="View"/> was set).</summary>
    public void ResetView()
    {
        if (!TryRead(out var p)) return;
        p.CustomView = 0;
        Write(p);
    }

    /// <summary>
    /// Takes them off this screen: their client leaves the game before the next frame. The first player cannot be taken
    /// out (<see cref="Session.Leave"/> ends the game for the whole screen).
    /// </summary>
    /// <returns>False for the first player and for somebody who already left.</returns>
    public bool Remove() => Native.Api->LocalPlayerRemove(LocalPlayers.Client(), Number) != 0;

    private bool TryRead(out NativeLocalPlayer info)
    {
        foreach (var p in LocalPlayers.Read())
            if (p.Number == Number)
            {
                info = p;
                return true;
            }
        info = default;
        return false;
    }

    private static void Write(NativeLocalPlayer info) => Native.Api->LocalPlayerSet(LocalPlayers.Client(), &info);

    /// <summary>The same player of the screen.</summary>
    /// <param name="other">The other one.</param>
    public bool Equals(LocalPlayer other) => Number == other.Number;
    /// <inheritdoc/>
    public override bool Equals(object? obj) => obj is LocalPlayer other && Equals(other);
    /// <inheritdoc/>
    public override int GetHashCode() => Number;
    /// <summary>The same player of the screen.</summary>
    public static bool operator ==(LocalPlayer a, LocalPlayer b) => a.Equals(b);
    /// <summary>Different players of the screen.</summary>
    public static bool operator !=(LocalPlayer a, LocalPlayer b) => !a.Equals(b);
    /// <inheritdoc/>
    public override string ToString() => $"local player {Number}";
}

/// <summary>
/// Client: the people who play on this screen. Each of them has a client of their own: a connection, an account, a world
/// and a copy of the game's client systems. A split screen therefore plays online like that many game clients do, and the
/// game's code stays what it is for one player: in every copy <c>Input</c>, <c>Net.Self</c>, the camera and the UI are
/// that player's.
/// </summary>
/// <remarks>
/// <para><b>Who goes where.</b> The first player's client is there from the start. The others get theirs when the game
/// starts (<see cref="Session.StartLocal"/>, <see cref="Session.Connect"/>), or at once when they join in the middle of
/// it, and lose it when the game ends: a menu runs once, for the first player. <see cref="Session.Leave"/> called by the
/// first player's code ends the game for the whole screen, called by another player's code it takes only that player out.
/// </para>
/// <para><b>Accounts.</b> With package me.auth every player signs in on their own: when the engine cannot do it silently,
/// their client shows the game's login screen in their part of the screen. Without it they are players of the local game
/// (<c>local</c>, <c>local:2</c>, ...) or guests with an id of their own in a friend's game.</para>
/// <para><b>Prefs.</b> Every player has their own <see cref="Prefs"/>; what they never set reads as the first player's,
/// so the volume and the key bindings do not start over.</para>
/// <para><b>Cost.</b> Every player's world is simulated, received and drawn on its own. There is no limit on their number.
/// For players who share one connection and one world, see <see cref="Input.Player(int)"/>.</para>
/// </remarks>
/// <example>
/// "Press Start to join", in the first player's code:
/// <code>
/// public sealed class JoinSystem : ClientSystem
/// {
///     public override void OnTick(float dt)
///     {
///         if (!LocalPlayers.Me.IsFirst) return;
///         for (int slot = 0; slot &lt; Input.MaxPlayers; slot++)
///             if (Input.Gamepad(slot).WasPressed(GamepadButton.Start)) LocalPlayers.Add(slot);
///     }
/// }
/// </code>
/// </example>
public static unsafe class LocalPlayers
{
    /// <summary>How many people play on this screen (at least 1).</summary>
    public static int Count => Math.Max(1, Native.Api->LocalPlayers(Client(), null, 0));

    /// <summary>Everyone on this screen, by number.</summary>
    public static IReadOnlyList<LocalPlayer> All => Array.ConvertAll(Read(), p => new LocalPlayer(p.Number));

    /// <summary>The player whose client runs this code.</summary>
    public static LocalPlayer Me => new(Native.Api->LocalPlayerNumber(Client()));

    /// <summary>A player by number (<see cref="LocalPlayer.Exists"/> says whether they are here).</summary>
    /// <param name="number">The number, from 0.</param>
    public static LocalPlayer Get(int number) => new(number);

    /// <summary>
    /// Another player joins this screen. In a game their client connects at the next frame; in a menu they wait until the
    /// first player starts or joins a game.
    /// </summary>
    /// <param name="gamepad">The slot of their gamepad (<see cref="Input.Gamepad(int)"/>), <see cref="LocalPlayer.NoGamepad"/>,
    /// or <see cref="LocalPlayer.AnyGamepad"/>: the engine picks a connected one nobody else has, and leaves the first one to
    /// the first player when there are two.</param>
    /// <param name="keyboardAndMouse">They also play with the keyboard, the mouse and the touch screen.</param>
    /// <returns>The new player, or null (with a warning in the log) where nobody can join.</returns>
    /// <example>
    /// <code>
    /// if (LocalPlayers.Add() is { } friend) Log.Info($"player {friend.Number + 1} plays with gamepad {friend.Gamepad}");
    /// </code>
    /// </example>
    public static LocalPlayer? Add(int gamepad = LocalPlayer.AnyGamepad, bool keyboardAndMouse = false)
    {
        byte* error = stackalloc byte[256];
        int number = Native.Api->LocalPlayerAdd(Client(), gamepad, keyboardAndMouse ? 1 : 0, error, 256);
        if (number >= 0) return new LocalPlayer(number);
        Log.Warn($"LocalPlayers.Add: {Marshal.PtrToStringUTF8((IntPtr)error)}");
        return null;
    }

    /// <summary>How the screen is divided between the players without a <see cref="LocalPlayer.View"/> of their own.</summary>
    public static SplitScreenLayout Layout
    {
        get => (SplitScreenLayout)Native.Api->LocalPlayerLayout(Client(), -1);
        set => Native.Api->LocalPlayerLayout(Client(), (int)value);
    }

    internal static NativeLocalPlayer[] Read()
    {
        void* client = Client();
        var players = new NativeLocalPlayer[Native.Api->LocalPlayers(client, null, 0)];
        fixed (NativeLocalPlayer* p = players) Native.Api->LocalPlayers(client, p, players.Length);
        return players;
    }

    internal static void* Client()
    {
        if (WorldContext.Current is not ClientContext client)
            throw new InvalidOperationException("LocalPlayers is for client systems (the server sees every player of a screen as a player of its own)");
        return (void*)client.NativeHost;
    }
}

using System.Text;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// The loading screen of this client's player. The engine shows it by itself when the map changes; game code shows it for its
/// own reasons, without a change of map: heavy work that takes a moment, a player moved to another place.
/// </summary>
/// <remarks>
/// <para>What it looks like is the game's: a UI document chosen in Project Settings &gt; Player &gt; Loading screen (or in a
/// map's settings), which reads <c>$progress</c>, <c>$busy</c>, <c>$step</c>, <c>$map</c> and what <see cref="SetVar(string, string)"/>
/// gave it.</para>
/// <para>The screen is up while somebody holds it, and goes once what the camera sees is loaded. For client systems; a server
/// shows it to players with <see cref="ServerNet.LoadingScreen(Player, string, Func{LoadingHold, Task})"/>.</para>
/// <para>While it covers the picture the game's input reads as released, so nobody walks blindly
/// (<see cref="AnyKeyPressed"/> still answers).</para>
/// </remarks>
/// <example>
/// <code>
/// await LoadingScreen.Run("@loading.planet", async load =&gt;
/// {
///     for (int i = 0; i &lt; pieces.Count; i++)
///     {
///         BuildPiece(pieces[i]);
///         load.Progress = (i + 1f) / pieces.Count;
///         await Work.Yield();
///     }
/// });
/// </code>
/// </example>
public static unsafe class LoadingScreen
{
    /// <summary>
    /// Does heavy work behind the loading screen: waits until it covers the picture, runs <paramref name="work"/>, waits until
    /// what the camera now sees is loaded. The screen goes also when the work throws (the exception comes out of this).
    /// </summary>
    /// <param name="text">What happens now, for the player ("@key": from the game's texts).</param>
    /// <param name="work">The work, in pieces (<see cref="Work.Yield"/>); it says how far it is with <see cref="LoadingHold.Progress"/>.</param>
    /// <returns>A task that ends when the player sees the game again. Inside of another screen it ends with the work.</returns>
    /// <exception cref="InvalidOperationException">Not in a client's code.</exception>
    public static Task Run(string text, Func<LoadingHold, Task> work)
    {
        ArgumentNullException.ThrowIfNull(work);
        return LoadingWork.Run(Client(), Show(text), work);
    }

    /// <summary>As <see cref="Run(string, Func{LoadingHold, Task})"/>, for work that has nothing to wait for: the picture stands
    /// still while it runs.</summary>
    /// <param name="text">What happens now, for the player ("@key": from the game's texts).</param>
    /// <param name="work">The work.</param>
    /// <returns>A task that ends when the player sees the game again.</returns>
    /// <exception cref="InvalidOperationException">Not in a client's code.</exception>
    public static Task Run(string text, Action<LoadingHold> work)
    {
        ArgumentNullException.ThrowIfNull(work);
        return Run(text, load =>
        {
            work(load);
            return Task.CompletedTask;
        });
    }

    /// <summary>
    /// Shows the screen until the returned hold is disposed: for a wait that starts in one place and ends in another ("press
    /// any key"). Several holds may overlap; the screen goes with the last one.
    /// </summary>
    /// <param name="text">What happens now, for the player ("@key": from the game's texts); empty: what was there.</param>
    /// <returns>The hold. The engine ends it when this world ends or its code is reloaded.</returns>
    /// <exception cref="InvalidOperationException">Not in a client's code.</exception>
    /// <example>
    /// <code>
    /// _waiting = LoadingScreen.Show("@loading.press_any_key");
    /// // in OnUpdate:
    /// if (_waiting != null &amp;&amp; LoadingScreen.AnyKeyPressed) { _waiting.Dispose(); _waiting = null; }
    /// </code>
    /// </example>
    public static LoadingHold Show(string text = "")
    {
        void* client = (void*)Client();
        using var t = new Utf8String(text ?? "");
        return new LoadingHold((nint)client, server: false, Native.Api->LoadingHold(client, t.Ptr), text ?? "");
    }

    /// <summary>The player does not see the game now. False as soon as the screen starts to fade out.</summary>
    public static bool IsShown => State().Covers != 0;
    /// <summary>0..1 over everything the screen waits for; never goes back while it is up.</summary>
    public static float Progress => State().Progress;
    /// <summary>Nobody knows how long the current step takes: show something that moves instead of the progress.</summary>
    public static bool IsBusy => State().Busy != 0;
    /// <summary>How much of the picture it covers, 0..1 (fading in and out): for a game that draws its own.</summary>
    public static float Opacity => State().Alpha;
    /// <summary>A key, button or finger went down this frame while the screen covered the picture ("press any key").</summary>
    public static bool AnyKeyPressed => State().AnyKey != 0;

    /// <summary>What happens now: the text of a hold as it was given ("@key"), or a step of the engine ("Models").</summary>
    public static string Step
    {
        get
        {
            void* client = (void*)Client();
            uint length = Native.Api->LoadingState(client, null, null, 0);
            if (length == 0) return "";
            var buffer = new byte[length + 1];
            fixed (byte* p = buffer) length = Math.Min(Native.Api->LoadingState(client, null, p, (uint)buffer.Length), length);
            return Encoding.UTF8.GetString(buffer, 0, (int)length);
        }
    }

    /// <summary>A value for the screen's document, read there as <c>$name</c>: a tip, the name of a chapter. It stays for the
    /// next screens.</summary>
    /// <param name="name">Its name, without the $.</param>
    /// <param name="value">The text.</param>
    /// <example>
    /// <code>
    /// LoadingScreen.SetVar("tip", Tips.Random());
    /// </code>
    /// </example>
    public static void SetVar(string name, string value) => SetVar(name, 0, value, 0.0);
    /// <summary>A number for the screen's document, read there as <c>$name</c>.</summary>
    /// <param name="name">Its name, without the $.</param>
    /// <param name="value">The number.</param>
    public static void SetVar(string name, double value) => SetVar(name, 1, "", value);
    /// <summary>Yes or no for the screen's document, read there as <c>$name</c> (1 or 0).</summary>
    /// <param name="name">Its name, without the $.</param>
    /// <param name="value">The value.</param>
    public static void SetVar(string name, bool value) => SetVar(name, 2, "", value ? 1.0 : 0.0);

    private static void SetVar(string name, int kind, string text, double number)
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        using var n = new Utf8String(name.TrimStart('$'));
        using var t = new Utf8String(text ?? "");
        Native.Api->LoadingSetVar((void*)Client(), n.Ptr, kind, t.Ptr, number);
    }

    private static nint Client() => WorldContext.Current is ClientContext client
        ? client.NativeHost
        : throw new InvalidOperationException("LoadingScreen belongs to a client: use it in client systems (a server shows it to players with Net.LoadingScreen)");

    private static NativeLoadingState State() => State(Client());
    internal static NativeLoadingState State(nint client)
    {
        NativeLoadingState state;
        Native.Api->LoadingState((void*)client, &state, null, 0);
        return state;
    }

    // Nobody holds the screen, but the camera's surroundings are still on their way.
    internal static bool OnlyViewIsLeft(nint client)
    {
        var state = State(client);
        return state.Covers != 0 && state.Held == 0;
    }
}

/// <summary>
/// A reason to keep a loading screen up (<see cref="LoadingScreen.Show"/>, <see cref="ServerNet.HoldLoadingScreen(Player, string)"/>).
/// Dispose it to let the screen go.
/// </summary>
public sealed unsafe class LoadingHold : IDisposable
{
    private readonly nint _host;
    private readonly bool _server;
    private ulong _id;
    private float _progress;
    private string _text;

    internal LoadingHold(nint host, bool server, ulong id, string text)
    {
        _host = host;
        _server = server;
        _id = id;
        _text = text;
    }

    /// <summary>How far this wait is, 0..1: its part of the screen's bar. It never goes back. A hold that never sets it counts as
    /// "nobody knows how long".</summary>
    public float Progress
    {
        get => _progress;
        set
        {
            _progress = Math.Max(_progress, float.IsFinite(value) ? Math.Clamp(value, 0f, 1f) : 0f);
            Change(LoadingChange.Progress, _progress, null);
        }
    }

    /// <summary>What happens now, for the player ("@key": from the game's texts).</summary>
    public string Text
    {
        get => _text;
        set
        {
            _text = value ?? "";
            using var t = new Utf8String(_text);
            Change(LoadingChange.Text, 0f, t.Ptr);
        }
    }

    /// <summary>The screen covers the picture: what happens now is not seen. On the server: every player it is for has said so,
    /// or took longer than the project allows (Player &gt; Loading screen &gt; Wait for a player's screen). True after <see cref="Dispose"/>.</summary>
    public bool IsCovered => _id == 0 || (_server
        ? Native.Api->ServerLoadingCovered((void*)_host, _id) != 0
        : LoadingScreen.State(_host).Covered != 0);

    /// <summary>Lets the screen go, unless somebody else holds it. It fades once what the player's camera sees is loaded.</summary>
    public void Dispose()
    {
        Change(LoadingChange.Release, 0f, null);
        _id = 0;
    }

    private void Change(LoadingChange change, float progress, byte* text)
    {
        if (_id == 0) return;
        if (_server) Native.Api->ServerLoadingChange((void*)_host, _id, (int)change, progress, text);
        else Native.Api->LoadingChange((void*)_host, _id, (int)change, progress, text);
    }
}

/// <summary>The waiting of the calls above (C# has no await in unsafe code).</summary>
internal static class LoadingWork
{
    public static async Task Run(nint client, LoadingHold hold, Func<LoadingHold, Task> work)
    {
        await Behind(hold, work);
        while (LoadingScreen.OnlyViewIsLeft(client)) await Work.NextFrame();
    }

    public static async Task Behind(LoadingHold hold, Func<LoadingHold, Task> work)
    {
        using (hold)
        {
            while (!hold.IsCovered) await Work.NextFrame();
            await work(hold);
        }
    }

    public static async Task<AssetPreload> WhenReady(AssetPreload preload)
    {
        while (!preload.IsReady) await Work.NextFrame();
        return preload;
    }
}

/// <summary>Client: the loading screen came up (a change of map, <see cref="LoadingScreen.Run(string, Func{LoadingHold, Task})"/>, the
/// server): turn the music down.</summary>
[Event("MultiEngine.LoadingScreenShown")]
public partial struct LoadingScreenShown : IEvent
{
    /// <summary>The map being loaded; empty without a change of map.</summary>
    public FixedString64 Map;
}

/// <summary>Client: everything is loaded and the loading screen starts to fade out: the player sees the game.</summary>
[Event("MultiEngine.LoadingScreenHidden")]
public partial struct LoadingScreenHidden : IEvent
{
    /// <summary>The map that was loaded; empty without a change of map.</summary>
    public FixedString64 Map;
}

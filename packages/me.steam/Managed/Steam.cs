using System.Buffers.Binary;
using MultiEngine.Steamworks;

namespace MultiEngine;

/// <summary>
/// Steam on the player's computer (package me.steam): who is signed in, the overlay, DLC. The game's status and joining
/// friends are <see cref="Presence"/> and <see cref="Joining"/>; achievements are <see cref="SteamAchievements"/>, statistics
/// <see cref="SteamStats"/>, friends <see cref="SteamFriends"/>.
/// </summary>
/// <remarks>
/// Without Steam (not installed, not running, no library in the build) nothing here fails: <see cref="IsRunning"/> is false,
/// texts are null and calls do nothing. Use it from the first player's client systems: Steam has one user.
/// </remarks>
/// <example>
/// <code>
/// if (Steam.IsRunning) greeting.Text = $"Hello, {Steam.UserName}";
/// if (Steam.IsDlcInstalled(1234560)) UnlockDesertMap();
/// </code>
/// </example>
public static unsafe class Steam
{
    private static volatile bool s_overlayOpen;
    private static string? s_problem;

    /// <summary>Steam runs and took the game.</summary>
    public static bool IsRunning => SteamNative.Running;

    /// <summary>Why Steam is not there, for the developer (English); null while it runs or before the first client started.</summary>
    public static string? Problem => IsRunning ? null : s_problem;

    /// <summary>The player's SteamID64; 0 without Steam. A server cannot trust what a client says it is: sign-in is package me.auth.steam.</summary>
    public static ulong UserId => SteamNative.UserId;

    /// <summary>The player's name on Steam; null without it.</summary>
    public static string? UserName => SteamNative.Find("SteamFriends", "GetPersonaName", out var self, out var f)
        ? SteamNative.Text(((delegate* unmanaged[Cdecl]<IntPtr, byte*>)f)(self)) : null;

    /// <summary>
    /// The language the player chose for this game on Steam ("english", "polish", "brazilian"); null without it. For the first
    /// start of a game that has no language set.
    /// </summary>
    public static string? Language => SteamNative.Find("SteamApps", "GetCurrentGameLanguage", out var self, out var f)
        ? SteamNative.Text(((delegate* unmanaged[Cdecl]<IntPtr, byte*>)f)(self)) : null;

    /// <summary>The app id the game runs as; 0 without Steam.</summary>
    public static uint AppId => SteamNative.Find("SteamUtils", "GetAppID", out var self, out var f)
        ? ((delegate* unmanaged[Cdecl]<IntPtr, uint>)f)(self) : 0;

    /// <summary>The Steam overlay covers the game now: a single-player game may pause.</summary>
    public static bool IsOverlayOpen => s_overlayOpen;

    /// <summary>The overlay can be opened. Steam takes a moment after the start of the game, and players can turn it off.</summary>
    public static bool HasOverlay => SteamNative.Find("SteamUtils", "IsOverlayEnabled", out var self, out var f)
        && ((delegate* unmanaged[Cdecl]<IntPtr, byte>)f)(self) != 0;

    /// <summary>Opens the overlay.</summary>
    /// <param name="page">"friends", "community", "players", "settings", "officialgamegroup", "stats" or "achievements".</param>
    /// <returns>False without Steam.</returns>
    public static bool OpenOverlay(string page = "friends")
    {
        if (!SteamNative.Find("SteamFriends", "ActivateGameOverlay", out var self, out var f)) return false;
        fixed (byte* text = SteamNative.Utf8(page)) ((delegate* unmanaged[Cdecl]<IntPtr, byte*, void>)f)(self, text);
        return true;
    }

    /// <summary>Opens a web page in the overlay.</summary>
    /// <param name="address">A whole address, with https://.</param>
    /// <returns>False without Steam.</returns>
    public static bool OpenWebPage(string address)
    {
        if (!SteamNative.Find("SteamFriends", "ActivateGameOverlayToWebPage", out var self, out var f)) return false;
        fixed (byte* text = SteamNative.Utf8(address)) ((delegate* unmanaged[Cdecl]<IntPtr, byte*, int, void>)f)(self, text, 0);
        return true;
    }

    /// <summary>Opens a page of the store in the overlay (a DLC, the full game of a demo).</summary>
    /// <param name="appId">The page's app id.</param>
    /// <returns>False without Steam.</returns>
    public static bool OpenStore(uint appId)
    {
        if (!SteamNative.Find("SteamFriends", "ActivateGameOverlayToStore", out var self, out var f)) return false;
        ((delegate* unmanaged[Cdecl]<IntPtr, uint, int, void>)f)(self, appId, 0);
        return true;
    }

    /// <summary>The player owns a DLC and has it installed.</summary>
    /// <param name="appId">The DLC's app id.</param>
    public static bool IsDlcInstalled(uint appId) => SteamNative.Find("SteamApps", "BIsDlcInstalled", out var self, out var f)
        && ((delegate* unmanaged[Cdecl]<IntPtr, uint, byte>)f)(self, appId) != 0;

    // ---- the rest of Steam

    /// <summary>
    /// A message of Steam (a callback of the Steamworks SDK): its number and its bytes, laid out as in the SDK. For parts of
    /// Steam this package does not cover; called on the thread that reads Steam's messages, usually the client's.
    /// </summary>
    public static event Action<int, byte[]>? MessageReceived;

    /// <summary>
    /// A function of Steam's flat interface, for parts of Steam this package does not cover; <see cref="IntPtr.Zero"/> without
    /// Steam or when the library has none of that name.
    /// </summary>
    /// <param name="name">Its name without "SteamAPI_", e.g. "ISteamRemoteStorage_GetFileCount".</param>
    /// <example>
    /// <code>
    /// unsafe int CloudFiles()
    /// {
    ///     IntPtr self = Steam.Interface("SteamRemoteStorage"), count = Steam.Function("ISteamRemoteStorage_GetFileCount");
    ///     return self == 0 || count == 0 ? 0 : ((delegate* unmanaged[Cdecl]&lt;IntPtr, int&gt;)count)(self);
    /// }
    /// </code>
    /// </example>
    public static IntPtr Function(string name) => SteamNative.Function(name);

    /// <summary>An interface of Steam in the newest version the library has, the first argument of its functions.</summary>
    /// <param name="name">Its name, e.g. "SteamRemoteStorage".</param>
    public static IntPtr Interface(string name) => SteamNative.Interface(name);

    /// <summary>
    /// Reads Steam's messages now. The package does it every frame; only code that waits for an answer outside a frame needs it.
    /// </summary>
    public static void Pump() => SteamNative.Pump(Received);

    /// <summary>Starts Steam's part of the program, once (settings: Project Settings → Steam).</summary>
    internal static SteamStart Start(uint appId = 0, IEnumerable<string>? libraries = null)
    {
        var status = SteamNative.Start(appId, libraries, out string problem);
        s_problem = problem;
        return status;
    }

    private static void Received(int id, byte[] data)
    {
        try
        {
            SteamPlatform.Received(id, data);
            MessageReceived?.Invoke(id, data);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { Log.Error($"steam: message {id}: {ex}"); }
    }

    internal static void SetOverlay(bool open) => s_overlayOpen = open;

    /// <summary>A number in a message; 0 when it is shorter.</summary>
    internal static ulong Number64(byte[] data, int at) => data.Length >= at + 8 ? BinaryPrimitives.ReadUInt64LittleEndian(data.AsSpan(at)) : 0;
}

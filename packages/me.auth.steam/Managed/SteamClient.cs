using MultiEngine.Steamworks;

namespace MultiEngine.Authentication;

/// <summary>
/// The part of Steam sign-in needs: a ticket for the Web API. Steam itself is package me.steam, which loads the developer's
/// copy of the Steamworks SDK; <see cref="Load"/> says what is missing when it is not there.
/// </summary>
internal static class SteamClient
{
    public const int GetTicketForWebApiResponse = 168;  // k_iSteamUserCallbacks (100) + 68
    public const int MaxTicketBytes = 2560;

    /// <summary>The library file name of this platform.</summary>
    public static string LibraryName => OperatingSystem.IsWindows() ? "steam_api64.dll" : OperatingSystem.IsMacOS() ? "libsteam_api.dylib" : "libsteam_api.so";

    /// <summary>The library named by the sign-in's own settings ("library", "sdkPath"), tried before those of Project Settings → Steam.</summary>
    private static IEnumerable<string> Libraries(ProviderSettings settings)
    {
        if (settings.Text("library") is { } file) yield return file;
        if (settings.Text("sdkPath") is { } sdk)
            yield return Path.Combine(sdk, "redistributable_bin", OperatingSystem.IsWindows() ? "win64" : OperatingSystem.IsMacOS() ? "osx" : "linux64", LibraryName);
    }

    /// <summary>
    /// Starts Steam when it does not run yet. Throws <see cref="AuthException"/> ("steam_unavailable" / "steam_not_running")
    /// saying what is wrong; it may be tried again, e.g. after the player started Steam.
    /// </summary>
    public static void Load(ProviderSettings settings, uint appId)
    {
        switch (Steam.Start(appId, Libraries(settings)))
        {
            case SteamStart.Running: return;
            case SteamStart.NoSteam: throw new AuthException("steam_not_running", Steam.Problem ?? "Steam is not running (start Steam and sign in)");
            case SteamStart.NoLibrary:
                throw new AuthException("steam_unavailable",
                    $"{LibraryName}: {Steam.Problem} (Project Settings → Auth → steam → \"sdkPath\" or \"library\" work too)");
            default: throw new AuthException("steam_unavailable", Steam.Problem ?? "the Steam API did not start");
        }
    }

    /// <summary>The Steam user's persona name, or null.</summary>
    public static string? PersonaName => Steam.UserName;

    /// <summary>Asks Steam for a ticket for the Web API and waits for it, as hex.</summary>
    public static async Task<string> TicketForWebApiAsync(string identity, TimeSpan patience, CancellationToken cancel)
    {
        // The answer may come before the handle is known here, and on another thread: the game reads Steam's messages too.
        var answers = new System.Collections.Concurrent.ConcurrentQueue<byte[]>();
        Action<int, byte[]> listener = (id, data) =>
        {
            if (id == GetTicketForWebApiResponse) answers.Enqueue(data);
        };
        Steam.MessageReceived += listener;
        try
        {
            uint handle = Request(identity);
            if (handle == 0) throw new AuthException("steam_unavailable", "Steam gave no ticket");
            var deadline = DateTime.UtcNow + patience;
            while (DateTime.UtcNow < deadline)
            {
                Steam.Pump();
                while (answers.TryDequeue(out var data))
                    if (ReadTicketResponse(data, handle) is { } hex) return hex;
                await Task.Delay(20, cancel);
            }
            Cancel(handle);
        }
        finally { Steam.MessageReceived -= listener; }
        throw new AuthException(RejectCodes.AuthUnavailable, "Steam did not send the ticket in time");
    }

    private static unsafe uint Request(string identity)
    {
        if (!SteamNative.Find("SteamUser", "GetAuthTicketForWebApi", out var self, out var f)) return 0;
        fixed (byte* text = SteamNative.Utf8(identity)) return ((delegate* unmanaged[Cdecl]<IntPtr, byte*, uint>)f)(self, text);
    }

    /// <summary>
    /// GetTicketForWebApiResponse_t: HAuthTicket m_hAuthTicket (u32), EResult m_eResult (i32), int m_cubTicket,
    /// uint8 m_rgubTicket[2560]. The ticket as hex, or null when it is another ticket's answer.
    /// </summary>
    internal static string? ReadTicketResponse(ReadOnlySpan<byte> data, uint handle)
    {
        if (data.Length < 12) return null;
        uint ticket = BitConverter.ToUInt32(data[..4]);
        int result = BitConverter.ToInt32(data[4..8]);
        int size = BitConverter.ToInt32(data[8..12]);
        if (ticket != handle) return null;
        if (result != 1) throw new AuthException(RejectCodes.AuthUnavailable, $"Steam refused the ticket (EResult {result})");
        if (size <= 0 || size > MaxTicketBytes || 12 + size > data.Length) throw new AuthException(RejectCodes.AuthUnavailable, "a broken ticket from Steam");
        return Convert.ToHexString(data.Slice(12, size));
    }

    /// <summary>Tells Steam a ticket is no longer needed.</summary>
    private static unsafe void Cancel(uint handle)
    {
        if (SteamNative.Find("SteamUser", "CancelAuthTicket", out var self, out var f)) ((delegate* unmanaged[Cdecl]<IntPtr, uint, void>)f)(self, handle);
    }
}

using System.Runtime.InteropServices;

namespace MultiEngine.Authentication;

/// <summary>
/// The Steam client API (steam_api64.dll / libsteam_api.so / libsteam_api.dylib), loaded at run time
/// through its flat C interface: the parts sign-in needs. The library is the developer's own copy of
/// the Steamworks SDK (it is not part of the engine); <see cref="Load"/> says what is missing when it is
/// not there.
/// </summary>
internal static unsafe class SteamClient
{
    public const int GetTicketForWebApiResponse = 168;  // k_iSteamUserCallbacks (100) + 68
    public const int MaxTicketBytes = 2560;

    private static readonly object s_lock = new();
    private static IntPtr s_library;
    private static string? s_failure;
    private static bool s_initialized;
    private static IntPtr s_user, s_friends;
    private static int s_pipe;

    private static delegate* unmanaged[Cdecl]<IntPtr> s_userAccessor;
    private static delegate* unmanaged[Cdecl]<IntPtr, byte*, uint> s_getTicketForWebApi;
    private static delegate* unmanaged[Cdecl]<IntPtr, uint, void> s_cancelTicket;
    private static delegate* unmanaged[Cdecl]<IntPtr, ulong> s_getSteamId;
    private static delegate* unmanaged[Cdecl]<IntPtr, byte*> s_getPersonaName;
    private static delegate* unmanaged[Cdecl]<int, void> s_runFrame;
    private static delegate* unmanaged[Cdecl]<int, CallbackMsg*, byte> s_getNextCallback;
    private static delegate* unmanaged[Cdecl]<int, void> s_freeLastCallback;

    [StructLayout(LayoutKind.Sequential)]
    private struct CallbackMsg
    {
        public int User;
        public int Callback;
        public byte* Param;
        public int ParamSize;
    }

    /// <summary>The library file name of this platform.</summary>
    public static string LibraryName => OperatingSystem.IsWindows() ? "steam_api64.dll" : OperatingSystem.IsMacOS() ? "libsteam_api.dylib" : "libsteam_api.so";

    /// <summary>Where the library is in a Steamworks SDK folder.</summary>
    public static string InSdk(string sdk) => Path.Combine(sdk, "redistributable_bin",
        OperatingSystem.IsWindows() ? "win64" : OperatingSystem.IsMacOS() ? "osx" : "linux64", LibraryName);

    /// <summary>Where to look for the library: the settings ("library", "sdkPath"), ME_STEAMWORKS_SDK, next to the game.</summary>
    public static IEnumerable<string> Candidates(ProviderSettings settings)
    {
        if (settings.Text("library") is { } file) yield return file;
        if (settings.Text("sdkPath") is { } sdk) yield return InSdk(sdk);
        if (Environment.GetEnvironmentVariable("ME_STEAMWORKS_SDK") is { Length: > 0 } env) yield return InSdk(env);
        yield return Path.Combine(AppContext.BaseDirectory, LibraryName);
        if (Environment.ProcessPath is { } exe && Path.GetDirectoryName(exe) is { } dir) yield return Path.Combine(dir, LibraryName);
    }

    /// <summary>Loads and starts the Steam API once. Throws <see cref="AuthException"/> ("steam_unavailable" / "steam_not_running") saying what is wrong.</summary>
    public static void Load(ProviderSettings settings, uint appId)
    {
        lock (s_lock)
        {
            if (s_initialized) return;
            if (s_failure is not null) throw new AuthException(s_failure.StartsWith("Steam is not running", StringComparison.Ordinal) ? "steam_not_running" : "steam_unavailable", s_failure);
            try
            {
                if (s_library == IntPtr.Zero) s_library = Open(settings);
                // Steam needs the app id: steam_appid.txt next to the executable, or these variables (play mode, tests).
                if (appId != 0 && Environment.GetEnvironmentVariable("SteamAppId") is null)
                {
                    Environment.SetEnvironmentVariable("SteamAppId", appId.ToString());
                    Environment.SetEnvironmentVariable("SteamGameId", appId.ToString());
                }
                Init();
                s_userAccessor = (delegate* unmanaged[Cdecl]<IntPtr>)Export("SteamAPI_SteamUser_v023", "SteamAPI_SteamUser_v022", "SteamAPI_SteamUser_v021");
                s_getTicketForWebApi = (delegate* unmanaged[Cdecl]<IntPtr, byte*, uint>)Export("SteamAPI_ISteamUser_GetAuthTicketForWebApi");
                s_cancelTicket = (delegate* unmanaged[Cdecl]<IntPtr, uint, void>)Export("SteamAPI_ISteamUser_CancelAuthTicket");
                s_getSteamId = (delegate* unmanaged[Cdecl]<IntPtr, ulong>)Export("SteamAPI_ISteamUser_GetSteamID");
                var friends = (delegate* unmanaged[Cdecl]<IntPtr>)Export("SteamAPI_SteamFriends_v017", "SteamAPI_SteamFriends_v016", "SteamAPI_SteamFriends_v015");
                s_getPersonaName = (delegate* unmanaged[Cdecl]<IntPtr, byte*>)Export("SteamAPI_ISteamFriends_GetPersonaName");
                var manualInit = (delegate* unmanaged[Cdecl]<void>)Export("SteamAPI_ManualDispatch_Init");
                var pipe = (delegate* unmanaged[Cdecl]<int>)Export("SteamAPI_GetHSteamPipe");
                s_runFrame = (delegate* unmanaged[Cdecl]<int, void>)Export("SteamAPI_ManualDispatch_RunFrame");
                s_getNextCallback = (delegate* unmanaged[Cdecl]<int, CallbackMsg*, byte>)Export("SteamAPI_ManualDispatch_GetNextCallback");
                s_freeLastCallback = (delegate* unmanaged[Cdecl]<int, void>)Export("SteamAPI_ManualDispatch_FreeLastCallback");
                manualInit();
                s_pipe = pipe();
                s_user = s_userAccessor();
                s_friends = friends();
                if (s_user == IntPtr.Zero) throw new AuthException("steam_unavailable", "the Steam API gave no ISteamUser");
                s_initialized = true;
            }
            catch (AuthException ex)
            {
                s_failure = ex.Message;
                throw;
            }
        }
    }

    private static IntPtr Open(ProviderSettings settings)
    {
        var tried = new List<string>();
        foreach (string path in Candidates(settings))
        {
            tried.Add(path);
            if (File.Exists(path) && NativeLibrary.TryLoad(path, out var handle)) return handle;
        }
        if (NativeLibrary.TryLoad(LibraryName, out var system)) return system;
        throw new AuthException("steam_unavailable",
            $"{LibraryName} (Steamworks SDK) not found. Download the SDK from partner.steamgames.com and set Project Settings → Auth → steam → " +
            $"\"sdkPath\" (or \"library\", or the environment variable ME_STEAMWORKS_SDK). Looked in: {string.Join("; ", tried)}");
    }

    private static void Init()
    {
        // Steamworks 1.58+: SteamAPI_InitFlat(SteamErrMsg*) -> ESteamAPIInitResult; older SDKs: bool SteamAPI_Init().
        if (NativeLibrary.TryGetExport(s_library, "SteamAPI_InitFlat", out var flat))
        {
            byte* message = stackalloc byte[1024];
            message[0] = 0;
            int result = ((delegate* unmanaged[Cdecl]<byte*, int>)flat)(message);
            if (result == 0) return;
            string text = Marshal.PtrToStringUTF8((IntPtr)message) ?? "";
            throw new AuthException(result == 2 ? "steam_not_running" : "steam_unavailable",
                result == 2 ? "Steam is not running (start Steam and sign in)" : $"the Steam API did not start ({result}): {text}");
        }
        var legacy = (delegate* unmanaged[Cdecl]<byte>)Export("SteamAPI_Init");
        if (legacy() == 0) throw new AuthException("steam_not_running", "Steam is not running, or this game's app id is not owned (start Steam and sign in)");
    }

    private static IntPtr Export(params string[] names)
    {
        foreach (string name in names)
            if (NativeLibrary.TryGetExport(s_library, name, out var address)) return address;
        throw new AuthException("steam_unavailable", $"{LibraryName} has no {names[0]} (use a Steamworks SDK 1.57 or newer)");
    }

    /// <summary>The signed-in Steam user (SteamID64).</summary>
    public static ulong SteamId => s_initialized ? s_getSteamId(s_user) : 0;

    /// <summary>The Steam user's persona name, or null.</summary>
    public static string? PersonaName => s_initialized && s_friends != IntPtr.Zero ? Marshal.PtrToStringUTF8((IntPtr)s_getPersonaName(s_friends)) : null;

    /// <summary>Asks Steam for a ticket for the Web API; it comes in a callback (<see cref="Pump"/>).</summary>
    public static uint RequestTicketForWebApi(string identity)
    {
        uint handle;
        lock (s_lock)
        {
            byte[] utf8 = System.Text.Encoding.UTF8.GetBytes(identity + "\0");
            fixed (byte* p = utf8) handle = s_getTicketForWebApi(s_user, p);
        }
        if (handle == 0) throw new AuthException("steam_unavailable", "Steam gave no ticket");
        return handle;
    }

    /// <summary>One round of Steam callbacks; the ticket when GetTicketForWebApiResponse_t for <paramref name="handle"/> came.</summary>
    public static string? Pump(uint handle)
    {
        lock (s_lock)
        {
            s_runFrame(s_pipe);
            string? found = null;
            CallbackMsg msg;
            while (s_getNextCallback(s_pipe, &msg) != 0)
            {
                try
                {
                    if (msg.Callback == GetTicketForWebApiResponse && found is null)
                        found = ReadTicketResponse(new ReadOnlySpan<byte>(msg.Param, msg.ParamSize), handle);
                }
                finally { s_freeLastCallback(s_pipe); }
            }
            return found;
        }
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
    public static void Cancel(uint handle)
    {
        lock (s_lock)
            if (s_initialized && handle != 0) s_cancelTicket(s_user, handle);
    }
}

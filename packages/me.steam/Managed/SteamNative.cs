using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine.Steamworks;

/// <summary>How starting Steam went (me::steam::SteamStatus).</summary>
internal enum SteamStart
{
    NotStarted = 0,
    Running = 1,
    NoLibrary = 2,
    NoSteam = 3,
    Refused = 4,
    Restarting = 5,
}

/// <summary>
/// The native part of the package (it owns Steam's library) and the library's functions by name. A function the library does
/// not have, or a Steam that does not run, gives a null pointer: callers then do nothing.
/// </summary>
internal static unsafe class SteamNative
{
    private const string Library = "me.steam";

    [DllImport(Library, EntryPoint = "meSteamStart")]
    private static extern int StartNative(uint appId, byte* libraries, byte* error, uint capacity);
    [DllImport(Library, EntryPoint = "meSteamStatus")]
    private static extern int StatusNative();
    [DllImport(Library, EntryPoint = "meSteamUserId")]
    private static extern ulong UserIdNative();
    [DllImport(Library, EntryPoint = "meSteamPump")]
    private static extern void PumpNative();
    [DllImport(Library, EntryPoint = "meSteamNextMessage")]
    private static extern int NextMessageNative(int* id, byte* buffer, uint capacity);
    [DllImport(Library, EntryPoint = "meSteamFunction")]
    private static extern IntPtr FunctionNative(byte* name);
    [DllImport(Library, EntryPoint = "meSteamInterface")]
    private static extern IntPtr InterfaceNative(byte* name);

    private static readonly Lock s_lock = new();
    private static readonly Dictionary<string, IntPtr> s_functions = new(StringComparer.Ordinal);
    private static readonly Lock s_reading = new();
    private static bool s_loaded;  // the native part was found: nothing else may call it before
    private static byte[] s_buffer = new byte[4096];

    public static SteamStart Start(uint appId, IEnumerable<string>? libraries, out string problem)
    {
        byte* error = stackalloc byte[2048];
        error[0] = 0;
        try
        {
            fixed (byte* list = Utf8(string.Join('\n', libraries ?? [])))
            {
                var status = (SteamStart)StartNative(appId, list, error, 2048);
                problem = Marshal.PtrToStringUTF8((IntPtr)error) ?? "";
                s_loaded = true;
                return status;
            }
        }
        catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException)
        {
            // a program without the package's native part (the dedicated server's tools, a browser)
            problem = "package me.steam is not part of this program, so nothing loads the Steamworks SDK";
            return SteamStart.NoLibrary;
        }
    }

    public static bool Running => s_loaded && StatusNative() == (int)SteamStart.Running;
    public static ulong UserId => s_loaded ? UserIdNative() : 0;

    /// <summary>A function of the library by its flat name without "SteamAPI_"; null when there is none now.</summary>
    public static IntPtr Function(string name)
    {
        if (!Running) return IntPtr.Zero;
        lock (s_lock)
        {
            if (s_functions.TryGetValue(name, out var known)) return known;
            fixed (byte* text = Utf8("SteamAPI_" + name)) known = FunctionNative(text);
            if (known == IntPtr.Zero) Log.Warn($"steam: the Steam library has no SteamAPI_{name}");
            return s_functions[name] = known;
        }
    }

    public static IntPtr Interface(string name)
    {
        if (!Running) return IntPtr.Zero;
        fixed (byte* text = Utf8(name)) return InterfaceNative(text);
    }

    /// <summary>An interface and one of its functions: false when either is missing.</summary>
    public static bool Find(string name, string method, out IntPtr self, out IntPtr function)
    {
        self = function = IntPtr.Zero;
        if (!Running) return false;
        self = Interface(name);
        function = self == IntPtr.Zero ? IntPtr.Zero : Function($"I{name}_{method}");
        return function != IntPtr.Zero;
    }

    /// <summary>Reads Steam's messages and gives them to <paramref name="handler"/>, one after the other whatever thread asks.</summary>
    public static void Pump(Action<int, byte[]> handler)
    {
        if (!Running) return;
        lock (s_reading)
        {
            PumpNative();
            while (true)
            {
                int id = 0, size;
                fixed (byte* buffer = s_buffer) size = NextMessageNative(&id, buffer, (uint)s_buffer.Length);
                if (size < 0) return;
                if (size > s_buffer.Length) { s_buffer = new byte[size]; continue; }
                handler(id, s_buffer.AsSpan(0, size).ToArray());
            }
        }
    }

    public static byte[] Utf8(string text)
    {
        byte[] bytes = new byte[Encoding.UTF8.GetByteCount(text) + 1];
        Encoding.UTF8.GetBytes(text, bytes);
        return bytes;
    }

    public static string? Text(byte* text) => text is null ? null : Marshal.PtrToStringUTF8((IntPtr)text);
}

using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine.Interop;

/// <summary>
/// Starts a web game. In a browser .NET runs first and hosts the engine, the other way round from the desktop: the
/// game's web project (made by the editor's Web build from templates/web) calls <see cref="Run"/> from its Main, and
/// the engine, linked into the same WebAssembly module, then draws its frames from the browser's animation frames.
/// See docs/design/web-builds.md. Not for game code.
/// </summary>
[System.ComponentModel.EditorBrowsable(System.ComponentModel.EditorBrowsableState.Never)]
public static unsafe class WebHost
{
    private static readonly TaskCompletionSource<int> s_ended = new();

    /// <summary>The game's own assemblies (Game.*), part of the page's .NET bundle: loaded by name instead of from files.</summary>
    public static IReadOnlyList<string> GameAssemblies { get; private set; } = Array.Empty<string>();

    // runtime/client/main.cpp (linked into MultiEngineWeb.o, a NativeFileReference of the web project)
    [DllImport("MultiEngineWeb", EntryPoint = "me_web_main")]
    private static extern int StartEngine(void* managedInit, byte* gameDirectory, byte* arguments);

    /// <summary>
    /// Starts the engine with the game in <paramref name="gameDirectory"/> (a folder of the page's file system) and
    /// the client's command line arguments. The returned task never ends while the page is open (the engine's frames
    /// need the runtime): await it at the end of Main. A failed start ends it with the engine's code.
    /// </summary>
    /// <param name="gameDirectory">The game's folder in the page's file system (game.json, the content packages).</param>
    /// <param name="arguments">The client's command line (see runtime/client/main.cpp).</param>
    /// <param name="gameAssemblies">The names of the game's assemblies (Game.Client, Game.Shared, ...).</param>
    public static Task<int> Run(string gameDirectory, string[] arguments, string[] gameAssemblies)
    {
        if (!OperatingSystem.IsBrowser()) throw new PlatformNotSupportedException("WebHost.Run starts a web game in a browser");
        GameAssemblies = gameAssemblies;
        var code = Start(gameDirectory, string.Join('\n', arguments));
        if (code != 0) s_ended.TrySetResult(code);
        return s_ended.Task;
    }

    private static int Start(string gameDirectory, string arguments)
    {
        delegate* unmanaged<void*, byte*, void*, int> init = &Bootstrap.Init;
        var directory = Encoding.UTF8.GetBytes(gameDirectory + "\0");
        var args = Encoding.UTF8.GetBytes(arguments + "\0");
        fixed (byte* d = directory)
        fixed (byte* a = args)
            return StartEngine((void*)init, d, a);  // (the engine copies both before it returns)
    }
}

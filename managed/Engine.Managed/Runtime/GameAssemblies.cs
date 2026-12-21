using System.Reflection;
using System.Runtime.Loader;

namespace MultiEngine.Runtime;

/// <summary>
/// Game code (Game.*.dll) is loaded into a collectible AssemblyLoadContext, so it can be
/// unloaded and loaded again (hot reload) without restarting the engine.
/// DLLs are loaded from memory, so the files are not locked and `dotnet build` can overwrite them.
/// </summary>
internal sealed class GameAssemblySet
{
    public readonly GameLoadContext? Context;  // null in a browser: the game's code is part of the .NET bundle
    public readonly List<Assembly> Assemblies = new();
    public readonly IReadOnlyList<Type> Types;

    private GameAssemblySet(GameLoadContext? context, IReadOnlyList<Type> types)
    {
        Context = context;
        Types = types;
    }

    public static GameAssemblySet Load(string directory)
    {
        var engine = typeof(GameSystem).Assembly;
        // In a browser the game's assemblies came with the page (WebHost.Run names them): no files, no unloading.
        var context = OperatingSystem.IsBrowser() ? null : new GameLoadContext(directory, engine);
        var assemblies = new List<Assembly> { engine };  // engine-level components (Transform) live here
        assemblies.AddRange(Packages.Enabled);           // then the enabled packages' (Model, Collider, ...)
        if (context is null)
        {
            foreach (var name in Interop.WebHost.GameAssemblies.OrderBy(n => n, StringComparer.Ordinal))
                assemblies.Add(AssemblyLoadContext.Default.LoadFromAssemblyName(new AssemblyName(name)));
        }
        else if (Directory.Exists(directory))  // a new project has no built scripts yet
        {
            foreach (var file in Directory.GetFiles(directory, "Game.*.dll").OrderBy(f => f, StringComparer.Ordinal))
                assemblies.Add(context.GetOrLoad(file));
        }

        var types = new List<Type>();
        foreach (var asm in assemblies)
        {
            try { types.AddRange(asm.GetTypes()); }
            catch (ReflectionTypeLoadException ex)
            {
                types.AddRange(ex.Types.OfType<Type>());
                foreach (var error in ex.LoaderExceptions.OfType<Exception>())
                    Log.Error($"loading {asm.GetName().Name}: {error.Message}");
            }
        }
        var set = new GameAssemblySet(context, types);
        set.Assemblies.AddRange(assemblies);
        return set;
    }

    public WeakReference Unload()
    {
        var weak = new WeakReference(Context);
        Context?.Unload();
        return weak;
    }
}

internal sealed class GameLoadContext : AssemblyLoadContext
{
    private readonly string _directory;
    private readonly Assembly _engine;

    public GameLoadContext(string directory, Assembly engine) : base("MultiEngine.Game", isCollectible: true)
    {
        _directory = directory;
        _engine = engine;
    }

    protected override Assembly? Load(AssemblyName name)
    {
        // Engine.Managed must be the very instance the native host loaded; a second copy would
        // have different (incompatible) IComponent/GameSystem types.
        if (name.Name == _engine.GetName().Name) return _engine;
        // so are the packages' assemblies (loaded once, next to the engine)
        if (Packages.Find(name.Name) is { } package) return package;
        var path = Path.Combine(_directory, name.Name + ".dll");
        return File.Exists(path) ? GetOrLoad(path) : null;  // null = framework assembly, default context
    }

    public Assembly GetOrLoad(string path)
    {
        var simpleName = Path.GetFileNameWithoutExtension(path);
        var existing = Assemblies.FirstOrDefault(a => a.GetName().Name == simpleName);
        if (existing != null) return existing;

        using var image = new MemoryStream(File.ReadAllBytes(path));
        var pdbPath = Path.ChangeExtension(path, ".pdb");
        using var symbols = File.Exists(pdbPath) ? new MemoryStream(File.ReadAllBytes(pdbPath)) : null;
        return LoadFromStream(image, symbols);
    }
}

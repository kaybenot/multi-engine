using System.Reflection;
using System.Runtime.Loader;

namespace MultiEngine.Runtime;

/// <summary>The C# assemblies of the enabled packages (loaded by Init, kept for the whole process).</summary>
internal static class Packages
{
    private static readonly Dictionary<string, Assembly> s_loaded = new(StringComparer.OrdinalIgnoreCase);
    private static readonly Dictionary<Assembly, ManagedPackage?> s_instances = new();
    private static List<Assembly> s_enabled = new();

    /// <summary>The assemblies of the packages enabled in the current project / game.</summary>
    public static IReadOnlyList<Assembly> Enabled => s_enabled;

    /// <summary>Loads the given assembly files (one path per line) into the engine's load context.</summary>
    public static void Load(string? list)
    {
        var engineContext = AssemblyLoadContext.GetLoadContext(typeof(GameSystem).Assembly) ?? AssemblyLoadContext.Default;
        var enabled = new List<Assembly>();
        foreach (var path in (list ?? "").Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        {
            var name = Path.GetFileNameWithoutExtension(path);
            if (!s_loaded.TryGetValue(name, out var assembly))
            {
                try
                {
                    // a browser: the package's assembly came with the page (the .NET bundle), by its name
                    assembly = OperatingSystem.IsBrowser() ? engineContext.LoadFromAssemblyName(new AssemblyName(name))
                                                           : engineContext.LoadFromAssemblyPath(Path.GetFullPath(path));
                }
                catch (Exception ex)
                {
                    Log.Error($"package assembly {name}: {ex.Message}");
                    continue;
                }
                s_loaded[name] = assembly;
            }
            enabled.Add(assembly);
        }
        s_enabled = enabled;
    }

    /// <summary>A loaded package assembly by its simple name (game assemblies referencing it get this instance).</summary>
    public static Assembly? Find(string? name) => name != null && s_loaded.TryGetValue(name, out var a) ? a : null;

    /// <summary>The id of the package an assembly belongs to; null for the game's code.</summary>
    public static string? IdOf(Assembly assembly) => s_instances.TryGetValue(assembly, out var instance) ? instance?.Id : null;

    private static IEnumerable<ManagedPackage> Instances()
    {
        foreach (var assembly in s_enabled)
        {
            if (!s_instances.TryGetValue(assembly, out var instance))
            {
                var attribute = assembly.GetCustomAttribute<PackageAssemblyAttribute>();
                try { instance = attribute is null ? null : (ManagedPackage?)Activator.CreateInstance(attribute.Type, nonPublic: true); }
                catch (Exception ex) { Log.Error($"package assembly {assembly.GetName().Name}: {ex.InnerException?.Message ?? ex.Message}"); }
                s_instances[assembly] = instance;
            }
            if (instance is not null) yield return instance;
        }
    }

    public static void TypesLoaded(IReadOnlyList<Type> types)
    {
        Editor.EditorTools.TypesLoaded(types);  // [EditorTool] methods for AI assistants
        Editor.EditorUi.TypesLoaded(types);     // editor windows, menu items, inspectors
        foreach (var p in Instances())
        {
            try { p.OnTypesLoaded(types); }
            catch (Exception ex) { Log.Error($"package {p.Id}: OnTypesLoaded: {ex}"); }
        }
    }

    public static void TypesUnloading()
    {
        Editor.EditorTools.TypesUnloading();
        Editor.EditorUi.TypesUnloading();
        // every loaded package, also ones switched off since: they may still hold game types
        foreach (var p in s_instances.Values)
        {
            if (p is null) continue;
            try { p.OnTypesUnloading(); }
            catch (Exception ex) { Log.Error($"package {p.Id}: OnTypesUnloading: {ex}"); }
        }
    }

    public static string Request(string package, string json)
    {
        if (package == Editor.EditorTools.RequestId) return Editor.EditorTools.Handle(json);
        if (package == Editor.EditorUi.RequestId) return Editor.EditorUi.Handle(json);
        foreach (var p in Instances())
            if (string.Equals(p.Id, package, StringComparison.Ordinal))
                return p.HandleRequest(json) ?? "{\"ok\":false,\"error\":\"the package does not answer requests\"}";
        return "{\"ok\":false,\"error\":" + System.Text.Json.JsonSerializer.Serialize($"package {package} has no C# part (is it enabled?)") + "}";
    }
}

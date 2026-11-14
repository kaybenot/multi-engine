using System.Reflection;

namespace MultiEngine.Authentication;

/// <summary>The providers, admission rules, account mapper and ban store found in the loaded types (engine packages, the game).</summary>
internal static class AuthRegistry
{
    private static volatile Snapshot s_current = new(new Dictionary<string, IAuthProvider>(StringComparer.Ordinal), Array.Empty<IPlayerAdmission>(), null, null);

    public sealed record Snapshot(IReadOnlyDictionary<string, IAuthProvider> Providers, IReadOnlyList<IPlayerAdmission> Admissions,
                                  IAccountMapper? Mapper, IBanStore? BanStore);

    public static Snapshot Current => s_current;

    public static IAuthProvider? Provider(string id) => s_current.Providers.TryGetValue(id, out var p) ? p : null;

    /// <summary>Finds the implementations in every loaded type (start and after every script build).</summary>
    public static void Scan(IEnumerable<Type> types)
    {
        var providers = new Dictionary<string, IAuthProvider>(StringComparer.Ordinal);
        var admissions = new List<IPlayerAdmission>();
        IAccountMapper? mapper = null;
        IBanStore? bans = null;
        // The engine's own first, so a game's provider with the same id replaces it.
        foreach (var type in types.Distinct().OrderBy(t => t.Assembly == typeof(AuthRegistry).Assembly ? 0 : 1).ThenBy(t => t.FullName, StringComparer.Ordinal))
        {
            if (type.IsAbstract || type.IsInterface || type.ContainsGenericParameters) continue;
            if (typeof(IAuthProvider).IsAssignableFrom(type) && Create<IAuthProvider>(type) is { } provider)
            {
                string id = provider.Id?.Trim() ?? "";
                if (id.Length == 0 || id == "session" || id.Any(c => !(char.IsAsciiLetterLower(c) || char.IsAsciiDigit(c) || c is '-' or '_' or '.')))
                {
                    Log.Error($"auth: provider {type.FullName} has an invalid id \"{id}\" (lower case letters, digits, '-', '_', '.'; not \"session\")");
                    continue;
                }
                if (providers.TryGetValue(id, out var earlier) && earlier.GetType().Assembly != typeof(AuthRegistry).Assembly)
                    Log.Warn($"auth: two providers \"{id}\": {earlier.GetType().FullName} and {type.FullName} (the second is used)");
                providers[id] = provider;
            }
            if (typeof(IPlayerAdmission).IsAssignableFrom(type) && Create<IPlayerAdmission>(type) is { } admission) admissions.Add(admission);
            if (typeof(IAccountMapper).IsAssignableFrom(type) && mapper is null) mapper = Create<IAccountMapper>(type);
            if (typeof(IBanStore).IsAssignableFrom(type) && type != typeof(FileBanStore) && bans is null) bans = Create<IBanStore>(type);
        }
        s_current = new Snapshot(providers, admissions.OrderBy(a => a.Order).ToList(), mapper, bans);
    }

    /// <summary>The game's assemblies are going away: forget their types (the engine's providers stay until the next scan).</summary>
    public static void Forget()
    {
        var own = typeof(AuthRegistry).Assembly;
        var s = s_current;
        bool Engine(object o) => o.GetType().Assembly == own || o.GetType().Assembly.GetName().Name?.StartsWith("MultiEngine.", StringComparison.Ordinal) == true;
        s_current = new Snapshot(s.Providers.Where(p => Engine(p.Value)).ToDictionary(p => p.Key, p => p.Value, StringComparer.Ordinal),
                                 s.Admissions.Where(Engine).ToList(), s.Mapper is { } m && Engine(m) ? m : null,
                                 s.BanStore is { } b && Engine(b) ? b : null);
    }

    private static T? Create<T>(Type type) where T : class
    {
        if (type.GetConstructor(BindingFlags.Public | BindingFlags.Instance, Type.EmptyTypes) is null)
        {
            Log.Warn($"auth: {type.FullName} needs a public parameterless constructor");
            return null;
        }
        try { return (T)Activator.CreateInstance(type)!; }
        catch (Exception ex)
        {
            Log.Error($"auth: cannot create {type.FullName}: {ex.InnerException?.Message ?? ex.Message}");
            return null;
        }
    }
}

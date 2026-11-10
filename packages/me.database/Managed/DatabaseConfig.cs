using System.Data.Common;
using System.Reflection;
using System.Runtime.Loader;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using MultiEngine.Runtime;

namespace MultiEngine.Data;

/// <summary>
/// Where the database is. From Project Settings → Database (ProjectSettings/Database.json):
/// <code>
/// {
///   "editor": { "provider": "sqlite",   "connection": "Data Source=Saved/Database/editor.db" },
///   "build":  { "provider": "postgres", "connection": "Host=db.example.com;Database=game;Username=game;Password=${GAME_DB_PASSWORD}" },
///   "flushInterval": 0.5,
///   "shutdownTimeout": 10
/// }
/// </code>
/// "editor" is used by play mode, "build" by the dedicated server of a game build. The server's
/// command line (--db-provider, --db) and the environment (ME_DB_PROVIDER, ME_DB_CONNECTION)
/// override the build profile, and ${NAME} in a connection string is replaced by the environment
/// variable NAME, so passwords never have to be in the project (or in git).
/// </summary>
internal sealed record DatabaseConfig(string Provider, string ConnectionString, string BaseDir, double FlushInterval, double ShutdownTimeout = 10)
{
    public const string DefaultEditorConnection = "Data Source=Saved/Database/editor.db";
    public const string DefaultBuildConnection = "Data Source=Saved/game.db";

    /// <summary>The connection string with passwords replaced by ***, for logs and the editor.</summary>
    public string Redacted => Redact(ConnectionString);

    /// <summary>The configuration a server world of this process uses.</summary>
    public static DatabaseConfig ForThisProcess()
    {
        var section = EngineEnvironment.Section("Database");
        bool editor = EngineEnvironment.Role == EngineRole.Editor;
        string profile = editor ? "editor" : "build";
        var p = section?[profile] as JsonObject;
        string provider = EngineEnvironment.Text(p?["provider"]) is { Length: > 0 } configured ? configured : "sqlite";
        string connection = EngineEnvironment.Text(p?["connection"]) ?? "";
        if (!editor)
        {
            provider = EngineEnvironment.Arg("dbProvider") ?? Environment.GetEnvironmentVariable("ME_DB_PROVIDER") ?? provider;
            connection = EngineEnvironment.Arg("db") ?? Environment.GetEnvironmentVariable("ME_DB_CONNECTION") ?? connection;
        }
        if (string.IsNullOrWhiteSpace(connection) && provider == "sqlite") connection = editor ? DefaultEditorConnection : DefaultBuildConnection;
        double flush = EngineEnvironment.Number(section?["flushInterval"]) ?? 0.5;
        double shutdown = EngineEnvironment.Number(section?["shutdownTimeout"]) ?? 10;
        return Create(provider, connection, BaseDirectory(), flush) with { ShutdownTimeout = Math.Clamp(shutdown, 0.1, 600) };
    }

    /// <summary>Relative SQLite paths are relative to the project (editor) or to the server's folder (builds).</summary>
    public static string BaseDirectory() =>
        string.IsNullOrEmpty(EngineEnvironment.ProjectDir) ? Directory.GetCurrentDirectory() : EngineEnvironment.ProjectDir;

    public static DatabaseConfig Create(string provider, string connection, string baseDir, double flushInterval = 0.5)
    {
        provider = provider.Trim().ToLowerInvariant() switch
        {
            "postgresql" or "pgsql" or "npgsql" => "postgres",
            "mariadb" => "mysql",
            var other => other,
        };
        if (provider is not ("sqlite" or "postgres" or "mysql"))
            throw new NotSupportedException($"unknown database provider '{provider}': use sqlite, postgres or mysql");
        connection = ExpandEnvironment(connection);
        if (string.IsNullOrWhiteSpace(connection))
            throw new InvalidOperationException($"no {provider} connection string: set it in Project Settings → Database");
        if (provider == "sqlite") connection = ResolveSqlitePath(connection, baseDir);
        return new DatabaseConfig(provider, connection, baseDir, Math.Clamp(flushInterval, 0, 60));
    }

    private static string ExpandEnvironment(string text) => Regex.Replace(text, @"\$\{([A-Za-z_][A-Za-z0-9_]*)\}", m =>
    {
        string? value = Environment.GetEnvironmentVariable(m.Groups[1].Value);
        if (value is null) Log.Warn($"database: environment variable {m.Groups[1].Value} is not set");
        return value ?? "";
    });

    private static string ResolveSqlitePath(string connection, string baseDir)
    {
        var builder = new DbConnectionStringBuilder { ConnectionString = connection };
        string? keyName = new[] { "Data Source", "DataSource", "Filename" }.FirstOrDefault(k => builder.ContainsKey(k));
        if (keyName is null) return connection;
        string path = Convert.ToString(builder[keyName]) ?? "";
        if (path.Length == 0 || path == ":memory:" || path.StartsWith("file:", StringComparison.OrdinalIgnoreCase)) return connection;
        if (!Path.IsPathRooted(path)) path = Path.GetFullPath(Path.Combine(baseDir, path));
        string? dir = Path.GetDirectoryName(path);
        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
        builder[keyName] = path;
        return builder.ConnectionString;
    }

    public static string Redact(string connection)
    {
        try
        {
            var builder = new DbConnectionStringBuilder { ConnectionString = connection };
            foreach (var key in builder.Keys.Cast<string>().ToList())
                if (key.Equals("password", StringComparison.OrdinalIgnoreCase) || key.Equals("pwd", StringComparison.OrdinalIgnoreCase))
                    builder[key] = "***";
            return builder.ConnectionString;
        }
        catch (ArgumentException)
        {
            return "(invalid connection string)";
        }
    }
}

/// <summary>
/// Loads the database drivers (Engine.DatabaseDrivers.dll and its dependencies from the
/// Database/ folder next to Engine.Managed.dll) into their own load context, the first time a
/// database is used. Servers that never use a database never load them, and clients do not
/// even have them.
/// </summary>
internal static class DatabaseDrivers
{
    private static readonly object s_lock = new();
    private static Func<string, DbProviderFactory?>? s_get;
    private static string s_versions = "";

    /// <summary>For tests and tools: another folder with the drivers.</summary>
    public static string? DirectoryOverride { get; set; }

    public static string Folder => DirectoryOverride ?? Environment.GetEnvironmentVariable("ME_DATABASE_DRIVERS")
        ?? Path.Combine(Path.GetDirectoryName(typeof(DatabaseDrivers).Assembly.Location) ?? AppContext.BaseDirectory, "Database");

    public static string Versions
    {
        get
        {
            Load();
            return s_versions;
        }
    }

    public static DbProviderFactory Get(string provider)
    {
        Load();
        return s_get!(provider) ?? throw new NotSupportedException($"no driver for database provider '{provider}'");
    }

    private static void Load()
    {
        lock (s_lock)
        {
            if (s_get != null) return;
            string path = Path.Combine(Folder, "Engine.DatabaseDrivers.dll");
            if (!File.Exists(path))
                throw new InvalidOperationException(
                    $"database drivers not found ({path}). Build the engine (build.bat); game builds get them when the Database module is enabled in the Package Manager.");
            var context = new DriverLoadContext(path);
            var assembly = context.LoadFromAssemblyPath(path);
            var type = assembly.GetType("MultiEngine.DatabaseDrivers.Drivers", throwOnError: true)!;
            s_get = type.GetMethod("Get", BindingFlags.Public | BindingFlags.Static)!.CreateDelegate<Func<string, DbProviderFactory?>>();
            s_versions = (string?)type.GetMethod("Describe", BindingFlags.Public | BindingFlags.Static)?.Invoke(null, null) ?? "";
        }
    }

    /// <summary>Resolves the drivers' dependencies (and the native SQLite library of this platform) from their deps.json.</summary>
    private sealed class DriverLoadContext : AssemblyLoadContext
    {
        private readonly AssemblyDependencyResolver _resolver;

        public DriverLoadContext(string mainAssembly) : base("MultiEngine.DatabaseDrivers", isCollectible: false)
        {
            _resolver = new AssemblyDependencyResolver(mainAssembly);
        }

        protected override Assembly? Load(AssemblyName name)
        {
            string? path = _resolver.ResolveAssemblyToPath(name);
            return path != null ? LoadFromAssemblyPath(path) : null;  // null: a framework assembly (shared with the engine)
        }

        protected override IntPtr LoadUnmanagedDll(string name)
        {
            string? path = _resolver.ResolveUnmanagedDllToPath(name);
            return path != null ? LoadUnmanagedDllFromPath(path) : IntPtr.Zero;
        }
    }
}

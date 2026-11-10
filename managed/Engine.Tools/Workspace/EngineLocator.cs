namespace MultiEngine.Tools.Workspace;

internal static class EngineLocator
{
    /// <summary>
    /// The engine folder: the tool is built into &lt;engine&gt;/bin/tools, so two levels up; the
    /// MULTI_ENGINE_DIR variable wins when it is set.
    /// </summary>
    public static string DefaultEngineDir()
    {
        string? env = Environment.GetEnvironmentVariable("MULTI_ENGINE_DIR");
        if (!string.IsNullOrWhiteSpace(env) && Directory.Exists(env)) return Path.GetFullPath(env);
        string dir = AppContext.BaseDirectory;
        var candidate = Path.GetFullPath(Path.Combine(dir, "..", ".."));
        return candidate;
    }

    public static string ManagedDir(string engineDir) => Path.Combine(engineDir, "bin", "managed");
    public static string GeneratorsDll(string engineDir) => Path.Combine(engineDir, "bin", "generators", "Engine.Generators.dll");
    public static string EngineManagedDll(string engineDir) => Path.Combine(ManagedDir(engineDir), "Engine.Managed.dll");
    public static string EngineSourcesDir(string engineDir) => Path.Combine(engineDir, "managed", "Engine.Managed");
    public static string DocsDir(string engineDir) => Path.Combine(engineDir, "bin", "docs");
    public static string TemplatesDir(string engineDir) => Path.Combine(engineDir, "templates", "scripts");
}

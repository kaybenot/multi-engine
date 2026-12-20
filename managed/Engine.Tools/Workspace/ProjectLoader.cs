using System.Diagnostics;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Xml.Linq;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;

namespace MultiEngine.Tools.Workspace;

/// <summary>A C# project as the compiler sees it.</summary>
internal sealed class ProjectData
{
    public required string ProjectFile { get; init; }
    public required string Name { get; init; }
    public required string AssemblyName { get; init; }
    public required CSharpParseOptions ParseOptions { get; init; }
    public required CSharpCompilationOptions CompilationOptions { get; init; }
    public List<string> SourceFiles { get; } = new();
    public List<string> AdditionalFiles { get; } = new();
    public List<string> AnalyzerConfigFiles { get; } = new();
    public List<(string Path, string[] Aliases)> References { get; } = new();
    public List<string> Analyzers { get; } = new();
    /// <summary>True when the project came from MSBuild; false = guessed from the folder (MSBuild failed).</summary>
    public bool Exact { get; init; }
    public string? Warning { get; set; }
    public string Directory => Path.GetDirectoryName(ProjectFile)!;
}

/// <summary>
/// Turns a .csproj into <see cref="ProjectData"/> with a design-time build: MSBuild runs up to the
/// compiler and reports the exact command line csc would get (sources, references, analyzers,
/// options, .editorconfig files) without compiling. So NuGet packages, extra items, defines and the
/// project's own settings all work, exactly as in <c>dotnet build</c>. If that fails (no SDK on the
/// PATH, broken project), the project is guessed from its folder so the editor still helps.
/// </summary>
internal static class ProjectLoader
{
    public static async Task<ProjectData> LoadAsync(string projectFile, string engineDir, CancellationToken ct)
    {
        string? error;
        try
        {
            var (args, err) = await DesignTimeArgsAsync(projectFile, engineDir, ct);
            error = err;
            if (args != null) return FromCommandLine(projectFile, args);
        }
        catch (OperationCanceledException) { throw; }
        catch (Exception ex) { error = ex.Message; }
        var guessed = Guess(projectFile, engineDir);
        guessed.Warning = $"MSBuild could not evaluate {Path.GetFileName(projectFile)} ({FirstLine(error)}); using a best guess of its files and references.";
        return guessed;
    }

    private static string FirstLine(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return "unknown error";
        var line = text.Split('\n').Select(l => l.Trim()).FirstOrDefault(l => l.Contains("error", StringComparison.OrdinalIgnoreCase)) ?? text.Trim().Split('\n')[0];
        return line.Length > 300 ? line[..300] + "..." : line;
    }

    public static string DotnetExecutable()
    {
        string? self = Environment.ProcessPath;
        if (self != null && Path.GetFileNameWithoutExtension(self).Equals("dotnet", StringComparison.OrdinalIgnoreCase)) return self;
        return "dotnet";
    }

    private static async Task<(string[]? Args, string? Error)> DesignTimeArgsAsync(string projectFile, string engineDir, CancellationToken ct)
    {
        var psi = new ProcessStartInfo(DotnetExecutable())
        {
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            UseShellExecute = false,
            CreateNoWindow = true,
            WorkingDirectory = Path.GetDirectoryName(projectFile)!,
        };
        foreach (var a in new[]
                 {
                     "msbuild", projectFile, "-restore", "-nologo", "-t:Compile",
                     "-p:SkipCompilerExecution=true", "-p:ProvideCommandLineArgs=true", "-p:BuildProjectReferences=false",
                     "-p:DesignTimeBuild=true", "-p:NonExistentFile=__multi_engine_design_time__",
                     "-p:Configuration=Debug", $"-p:MultiEngineDir={engineDir.TrimEnd('\\', '/')}",
                     "-getItem:CscCommandLineArgs",
                 })
            psi.ArgumentList.Add(a);
        psi.Environment["DOTNET_CLI_UI_LANGUAGE"] = "en";
        psi.Environment["DOTNET_NOLOGO"] = "1";
        psi.Environment["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1";
        psi.Environment["MSBUILDNOINPROCNODE"] = null;

        using var process = Process.Start(psi) ?? throw new InvalidOperationException("cannot start dotnet");
        using var reg = ct.Register(() => { try { process.Kill(true); } catch { } });
        var stdout = process.StandardOutput.ReadToEndAsync(ct);
        var stderr = process.StandardError.ReadToEndAsync(ct);
        await process.WaitForExitAsync(ct);
        string output = await stdout;
        string errors = await stderr;
        if (process.ExitCode != 0) return (null, output + errors);

        int start = output.IndexOf('{');
        if (start < 0) return (null, output + errors);
        using var json = JsonDocument.Parse(output[start..]);
        if (!json.RootElement.TryGetProperty("Items", out var items) || !items.TryGetProperty("CscCommandLineArgs", out var list))
            return (null, "MSBuild returned no compiler arguments");
        var args = list.EnumerateArray().Select(e => e.GetProperty("Identity").GetString() ?? "").Where(s => s.Length > 0).ToArray();
        return args.Length == 0 ? (null, "MSBuild returned no compiler arguments") : (args, null);
    }

    private static ProjectData FromCommandLine(string projectFile, string[] args)
    {
        string dir = Path.GetDirectoryName(projectFile)!;
        var parsed = CSharpCommandLineParser.Default.Parse(args, dir, sdkDirectory: null);
        string name = Path.GetFileNameWithoutExtension(projectFile);
        string assembly = parsed.CompilationName ?? (parsed.OutputFileName != null ? Path.GetFileNameWithoutExtension(parsed.OutputFileName) : name);

        var parse = parsed.ParseOptions;
        if (parse.DocumentationMode == DocumentationMode.None) parse = parse.WithDocumentationMode(DocumentationMode.Parse);
        var data = new ProjectData
        {
            ProjectFile = projectFile,
            Name = name,
            AssemblyName = assembly,
            ParseOptions = parse,
            CompilationOptions = parsed.CompilationOptions.WithMetadataReferenceResolver(null).WithSourceReferenceResolver(null).WithXmlReferenceResolver(null)
                .WithStrongNameProvider(null).WithAssemblyIdentityComparer(DesktopAssemblyIdentityComparer.Default),
            Exact = true,
        };
        foreach (var file in parsed.SourceFiles) data.SourceFiles.Add(Path.GetFullPath(file.Path));
        foreach (var file in parsed.AdditionalFiles) data.AdditionalFiles.Add(Path.GetFullPath(file.Path));
        foreach (var file in parsed.AnalyzerConfigPaths) data.AnalyzerConfigFiles.Add(Path.GetFullPath(file));
        foreach (var r in parsed.MetadataReferences)
            data.References.Add((Path.GetFullPath(r.Reference), r.Properties.Aliases.IsDefaultOrEmpty ? Array.Empty<string>() : r.Properties.Aliases.ToArray()));
        foreach (var a in parsed.AnalyzerReferences) data.Analyzers.Add(Path.GetFullPath(a.FilePath));
        return data;
    }

    // ------------------------------------------------------------------ fallback

    private static readonly string[] s_implicitUsings =
        { "System", "System.Collections.Generic", "System.IO", "System.Linq", "System.Net.Http", "System.Threading", "System.Threading.Tasks" };

    /// <summary>The project's files and references guessed from the folder and the engine's conventions.</summary>
    private static ProjectData Guess(string projectFile, string engineDir)
    {
        string dir = Path.GetDirectoryName(projectFile)!;
        string name = Path.GetFileNameWithoutExtension(projectFile);
        XDocument? xml = null;
        try { xml = XDocument.Load(projectFile); } catch { }
        string Prop(string p) => xml?.Descendants().FirstOrDefault(e => e.Name.LocalName == p)?.Value.Trim() ?? "";
        string assembly = Prop("AssemblyName") is { Length: > 0 } a ? a : name;
        bool nullable = !Prop("Nullable").Equals("disable", StringComparison.OrdinalIgnoreCase);

        var data = new ProjectData
        {
            ProjectFile = projectFile,
            Name = name,
            AssemblyName = assembly,
            ParseOptions = new CSharpParseOptions(LanguageVersion.Latest, DocumentationMode.Parse),
            CompilationOptions = new CSharpCompilationOptions(OutputKind.DynamicallyLinkedLibrary,
                nullableContextOptions: nullable ? NullableContextOptions.Enable : NullableContextOptions.Disable, allowUnsafe: true),
            Exact = false,
        };

        foreach (var file in EnumerateSources(dir)) data.SourceFiles.Add(file);
        // Packages/<id>/Scripts/<Shared|Server|Client|Editor>/ compile into Game.<area> (see the project template)
        string? area = name switch { "Game.Shared" => "Shared", "Game.Server" => "Server", "Game.Client" => "Client", "Game.Editor" => "Editor", _ => null };
        string? projectRoot = FindProjectRoot(dir);
        if (area != null && projectRoot != null && Directory.Exists(Path.Combine(projectRoot, "Packages")))
            foreach (var package in Directory.EnumerateDirectories(Path.Combine(projectRoot, "Packages")))
            {
                string scripts = Path.Combine(package, "Scripts", area);
                if (Directory.Exists(scripts)) data.SourceFiles.AddRange(EnumerateSources(scripts));
            }
        // samples imported from packages: Assets/Samples/<package>/<sample>/Scripts/<area>/ (Library/Engine.props)
        if (area != null && projectRoot != null && Directory.Exists(Path.Combine(projectRoot, "Assets", "Samples")))
            foreach (var scripts in Directory.EnumerateDirectories(Path.Combine(projectRoot, "Assets", "Samples"), "Scripts", SearchOption.AllDirectories))
                if (Directory.Exists(Path.Combine(scripts, area))) data.SourceFiles.AddRange(EnumerateSources(Path.Combine(scripts, area)));

        // the audio events: Engine.Generators makes the AudioEvents class of them (Library/Engine.props)
        if (name == "Game.Shared" && projectRoot != null && Directory.Exists(Path.Combine(projectRoot, "Audio", "Events")))
            data.AdditionalFiles.AddRange(Directory.EnumerateFiles(Path.Combine(projectRoot, "Audio", "Events"), "*.audioevent*", SearchOption.AllDirectories)
                .Where(f => f.EndsWith(".audioevent", StringComparison.OrdinalIgnoreCase) || f.EndsWith(".audioevent.meta", StringComparison.OrdinalIgnoreCase))
                .Select(Path.GetFullPath));
        // the input actions and the maps: the InputActions and MapNames classes (Library/Engine.props)
        // (and the collision layers, nav agents / areas, action tags, interaction types: the same files as Engine.props)
        if (name == "Game.Shared" && projectRoot != null)
        {
            foreach (string settings in new[] { "Input.json", "Physics.json", "Navigation.json", "Actions.json", "Interactions.json" })
            {
                string file = Path.Combine(projectRoot, "ProjectSettings", settings);
                if (File.Exists(file)) data.AdditionalFiles.Add(Path.GetFullPath(file));
            }
            if (Directory.Exists(Path.Combine(projectRoot, "Assets")))
                data.AdditionalFiles.AddRange(Directory.EnumerateFiles(Path.Combine(projectRoot, "Assets"), "*.map", SearchOption.AllDirectories).Select(Path.GetFullPath));
        }
        // the UI documents (package me.ui): the UiDocuments class of Game.Client (Library/Engine.props)
        if (name == "Game.Client" && projectRoot != null && Directory.Exists(Path.Combine(projectRoot, "Assets")))
            data.AdditionalFiles.AddRange(Directory.EnumerateFiles(Path.Combine(projectRoot, "Assets"), "*.meui*", SearchOption.AllDirectories)
                .Where(f => f.EndsWith(".meui", StringComparison.OrdinalIgnoreCase) || f.EndsWith(".meui.meta", StringComparison.OrdinalIgnoreCase))
                .Select(Path.GetFullPath));

        // framework: the reference assemblies of the runtime this tool runs on
        string runtimeDir = Path.GetDirectoryName(typeof(object).Assembly.Location)!;
        foreach (var dll in Directory.EnumerateFiles(runtimeDir, "*.dll"))
            if (IsManagedAssembly(dll)) data.References.Add((dll, Array.Empty<string>()));
        data.References.Add((EngineLocator.EngineManagedDll(engineDir), Array.Empty<string>()));
        // the C# assemblies of the project's packages: listed in Library/Engine.props by the editor
        if (projectRoot != null && File.Exists(Path.Combine(projectRoot, "Library", "Engine.props")))
        {
            try
            {
                foreach (var hint in XDocument.Load(Path.Combine(projectRoot, "Library", "Engine.props")).Descendants().Where(e => e.Name.LocalName == "HintPath"))
                    if (File.Exists(hint.Value.Trim())) data.References.Add((hint.Value.Trim(), Array.Empty<string>()));
            }
            catch { /* a broken file: the design-time build reports it */ }
        }
        foreach (var reference in xml?.Descendants().Where(e => e.Name.LocalName == "ProjectReference") ?? Enumerable.Empty<XElement>())
        {
            string? include = reference.Attribute("Include")?.Value;
            if (include == null) continue;
            string other = Path.GetFullPath(Path.Combine(dir, include.Replace('\\', Path.DirectorySeparatorChar)));
            data.References.Add((Path.ChangeExtension(other, null) + ".projectref", Array.Empty<string>()));  // resolved by name later
        }
        data.Analyzers.Add(EngineLocator.GeneratorsDll(engineDir));

        // ImplicitUsings
        string usings = Path.Combine(Path.GetTempPath(), "MultiEngine", "GlobalUsings.g.cs");
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(usings)!);
            File.WriteAllText(usings, string.Join("\n", s_implicitUsings.Select(u => $"global using global::{u};")) + "\n");
            data.SourceFiles.Add(usings);
        }
        catch (IOException) { }
        return data;
    }

    private static bool IsManagedAssembly(string path)
    {
        string name = Path.GetFileName(path);
        return !Regex.IsMatch(name, @"^(api-ms|clr|coreclr|hostfxr|hostpolicy|mscordaccore|mscordbi|mscorrc|msquic|Microsoft\.DiaSymReader\.Native|System\.IO\.Compression\.Native|libSystem)", RegexOptions.IgnoreCase);
    }

    public static IEnumerable<string> EnumerateSources(string dir)
    {
        var stack = new Stack<string>();
        stack.Push(dir);
        while (stack.Count > 0)
        {
            string d = stack.Pop();
            IEnumerable<string> files, dirs;
            try
            {
                files = Directory.EnumerateFiles(d, "*.cs");
                dirs = Directory.EnumerateDirectories(d);
            }
            catch (IOException) { continue; }
            catch (UnauthorizedAccessException) { continue; }
            foreach (var f in files) yield return Path.GetFullPath(f);
            foreach (var sub in dirs)
            {
                string n = Path.GetFileName(sub);
                if (n is "bin" or "obj" or ".git" or ".vs" or ".idea" or "node_modules" or "Library" or "Builds") continue;
                stack.Push(sub);
            }
        }
    }

    /// <summary>The game project folder (the one with Assets/ or ProjectSettings/) above a script folder.</summary>
    public static string? FindProjectRoot(string dir)
    {
        for (var d = new DirectoryInfo(dir); d != null; d = d.Parent)
            if (Directory.Exists(Path.Combine(d.FullName, "Assets")) || Directory.Exists(Path.Combine(d.FullName, "ProjectSettings")))
                return d.FullName;
        return null;
    }
}

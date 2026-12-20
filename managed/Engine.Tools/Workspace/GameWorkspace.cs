using System.Collections.Immutable;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.Diagnostics;
using Microsoft.CodeAnalysis.Host.Mef;
using Microsoft.CodeAnalysis.Text;

namespace MultiEngine.Tools.Workspace;

/// <summary>
/// The scripts of one game project as a Roslyn workspace: every .csproj under the project folder
/// (Scripts/Shared, Server, Client, ...) with project-to-project references, so a change in
/// Game.Shared is seen by Game.Server and Game.Client right away, without building.
///
/// Files open in an editor are "overlays": their text comes from the editor, not from disk.
/// Every method is thread-safe; readers take a <see cref="Solution"/> snapshot.
/// </summary>
internal sealed class GameWorkspace : IDisposable
{
    private readonly object _lock = new();
    private readonly Dictionary<string, SourceText> _open = new(PathComparer);
    private readonly SemaphoreSlim _loadGate = new(1, 1);
    private List<ProjectData> _projects = new();
    private HashSet<string> _generatorInputs = new(PathComparer);  // as they were when the projects were loaded
    private EngineSources? _engineSources;

    public static readonly StringComparer PathComparer = OperatingSystem.IsWindows() ? StringComparer.OrdinalIgnoreCase : StringComparer.Ordinal;

    public string Root { get; }
    public string EngineDir { get; }
    public AdhocWorkspace Workspace { get; }
    public Solution Solution => Workspace.CurrentSolution;
    public bool Loaded { get; private set; }
    /// <summary>Raised (on any thread) after the solution changed: load, reload, edits, files on disk.</summary>
    public event Action? Changed;
    /// <summary>Problems while loading, for the user (e.g. MSBuild failed and files were guessed).</summary>
    public IReadOnlyList<string> Warnings { get; private set; } = Array.Empty<string>();

    public GameWorkspace(string root, string engineDir)
    {
        Root = Path.GetFullPath(root);
        EngineDir = engineDir;
        var host = MefHostServices.Create(MefHostServices.DefaultAssemblies);
        Workspace = new AdhocWorkspace(host, "MultiEngine");
    }

    public void Dispose()
    {
        Workspace.Dispose();
        _loadGate.Dispose();
    }

    /// <summary>The .csproj files of the game (generated folders and packages' own projects left out).</summary>
    public List<string> FindProjectFiles()
    {
        var result = new List<string>();
        var stack = new Stack<string>();
        stack.Push(Root);
        while (stack.Count > 0)
        {
            string dir = stack.Pop();
            try
            {
                result.AddRange(Directory.EnumerateFiles(dir, "*.csproj"));
                foreach (var sub in Directory.EnumerateDirectories(dir))
                {
                    string n = Path.GetFileName(sub);
                    if (n is "Library" or "Builds" or "bin" or "obj" or ".git" or ".vs" or ".idea" or "node_modules" or "Packages" or "Assets") continue;
                    stack.Push(sub);
                }
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        result.Sort(StringComparer.Ordinal);
        return result;
    }

    /// <summary>(Re)loads every project. Open documents keep the editor's text.</summary>
    public async Task LoadAsync(CancellationToken ct)
    {
        await _loadGate.WaitAsync(ct);
        try
        {
            _generatorInputs = EnumerateGeneratorInputs();
            var files = FindProjectFiles();
            var loaded = await Task.WhenAll(files.Select(f => ProjectLoader.LoadAsync(f, EngineDir, ct)));
            var warnings = loaded.Where(p => p.Warning != null).Select(p => p.Warning!).ToList();
            if (files.Count == 0) warnings.Add($"No C# project (.csproj) found in {Root}.");
            var infos = BuildProjects(loaded);
            lock (_lock)
            {
                _projects = loaded.ToList();
                Workspace.ClearSolution();
                Workspace.AddSolution(SolutionInfo.Create(SolutionId.CreateNewId(), VersionStamp.Create(), projects: infos));
                var solution = Workspace.CurrentSolution;
                foreach (var (path, text) in _open)
                    solution = WithText(solution, path, text);
                Workspace.TryApplyChanges(solution);
                Warnings = warnings;
                Loaded = true;
            }
        }
        finally
        {
            _loadGate.Release();
        }
        Changed?.Invoke();
    }

    private static List<ProjectInfo> BuildProjects(IReadOnlyList<ProjectData> projects)
    {
        var infos = new List<ProjectInfo>();
        var ids = projects.ToDictionary(p => p, _ => ProjectId.CreateNewId());
        var byAssembly = new Dictionary<string, ProjectData>(StringComparer.OrdinalIgnoreCase);
        foreach (var p in projects)
        {
            byAssembly.TryAdd(p.AssemblyName, p);
            byAssembly.TryAdd(p.Name, p);
        }

        foreach (var p in projects)
        {
            var projectRefs = new List<ProjectReference>();
            var metadata = new List<MetadataReference>();
            foreach (var (path, aliases) in p.References)
            {
                string refName = Path.GetFileNameWithoutExtension(path);
                if (byAssembly.TryGetValue(refName, out var other) && other != p)
                {
                    projectRefs.Add(new ProjectReference(ids[other], aliases.Length == 0 ? default : aliases.ToImmutableArray()));
                    continue;
                }
                if (path.EndsWith(".projectref", StringComparison.Ordinal)) continue;
                var reference = References.Metadata(path, aliases);
                if (reference != null) metadata.Add(reference);
            }
            var analyzers = p.Analyzers.Select(References.Analyzer).Where(a => a != null).Cast<AnalyzerReference>().ToList();

            var documents = p.SourceFiles.Distinct(PathComparer).Select(file => MakeDocument(ids[p], file, p.Directory)).ToList();
            var additional = p.AdditionalFiles.Distinct(PathComparer).Select(file => MakeDocument(ids[p], file, p.Directory)).ToList();
            var configs = p.AnalyzerConfigFiles.Distinct(PathComparer).Where(File.Exists).Select(file => MakeDocument(ids[p], file, p.Directory)).ToList();

            var info = ProjectInfo.Create(ids[p], VersionStamp.Create(), p.Name, p.AssemblyName, LanguageNames.CSharp,
                    filePath: p.ProjectFile, outputFilePath: null,
                    compilationOptions: p.CompilationOptions, parseOptions: p.ParseOptions,
                    documents: documents, projectReferences: projectRefs, metadataReferences: metadata,
                    analyzerReferences: analyzers, additionalDocuments: additional)
                .WithAnalyzerConfigDocuments(configs);
            infos.Add(info);
        }
        return infos;
    }

    private static DocumentInfo MakeDocument(ProjectId project, string file, string projectDir)
    {
        string relative = Path.GetRelativePath(projectDir, Path.GetDirectoryName(file)!);
        var folders = relative.StartsWith("..", StringComparison.Ordinal) || relative == "." ? Array.Empty<string>() : relative.Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        return DocumentInfo.Create(DocumentId.CreateNewId(project), Path.GetFileName(file), folders, SourceCodeKind.Regular,
            TextLoader.From(TextAndVersion.Create(ReadText(file), VersionStamp.Create(), file)), file);
    }

    public static SourceText ReadText(string file)
    {
        try
        {
            using var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            return SourceText.From(stream, System.Text.Encoding.UTF8, SourceHashAlgorithm.Sha256);
        }
        catch (IOException) { return SourceText.From(""); }
        catch (UnauthorizedAccessException) { return SourceText.From(""); }
    }

    private static Solution WithText(Solution solution, string path, SourceText text)
    {
        foreach (var id in solution.GetDocumentIdsWithFilePath(path))
            solution = solution.WithDocumentText(id, text, PreservationMode.PreserveIdentity);
        return solution;
    }

    // ------------------------------------------------------------------ documents

    public Document? GetDocument(string path)
    {
        var solution = Solution;
        var id = solution.GetDocumentIdsWithFilePath(path).FirstOrDefault();
        return id == null ? null : solution.GetDocument(id);
    }

    public IReadOnlyList<string> OpenFiles()
    {
        lock (_lock) return _open.Keys.ToList();
    }

    public bool IsOpen(string path)
    {
        lock (_lock) return _open.ContainsKey(path);
    }

    public SourceText? OpenText(string path)
    {
        lock (_lock) return _open.TryGetValue(path, out var t) ? t : null;
    }

    public void Open(string path, SourceText text)
    {
        lock (_lock)
        {
            _open[path] = text;
            SetText(path, text, addIfMissing: true);
        }
        Changed?.Invoke();
    }

    public void Change(string path, SourceText text)
    {
        lock (_lock)
        {
            _open[path] = text;
            SetText(path, text, addIfMissing: true);
        }
        Changed?.Invoke();
    }

    public void Close(string path)
    {
        lock (_lock)
        {
            _open.Remove(path);
            if (File.Exists(path)) SetText(path, ReadText(path), addIfMissing: false);
            else RemoveFile(path);
        }
        Changed?.Invoke();
    }

    /// <summary>A file changed on disk (watched by the client). Returns true if the projects must be reloaded.</summary>
    public bool FileChanged(string path, bool deleted)
    {
        string ext = Path.GetExtension(path).ToLowerInvariant();
        if (ext is ".csproj" or ".props" or ".targets" or ".editorconfig" or ".globalconfig" || Path.GetFileName(path).Equals("Directory.Build.props", StringComparison.OrdinalIgnoreCase))
            return true;
        if (ext == ".dll" && !path.Contains(Path.DirectorySeparatorChar + "Library" + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))
            return true;  // a referenced assembly (engine rebuilt, package added)
        if (ext != ".cs") return false;
        lock (_lock)
        {
            if (_open.ContainsKey(path)) return false;  // the editor's text wins
            if (deleted || !File.Exists(path)) RemoveFile(path);
            else SetText(path, ReadText(path), addIfMissing: true);
        }
        Changed?.Invoke();
        return false;
    }

    /// <summary>
    /// Brings the documents that are not open in the editor up to date with the files on disk:
    /// changed, new and deleted scripts (written by another program, e.g. an AI assistant's tool,
    /// before the file watcher reported them). Returns true when something changed.
    /// </summary>
    public async Task<bool> SyncFromDiskAsync(CancellationToken ct)
    {
        var solution = Solution;
        var updates = new List<(string Path, SourceText? Text)>();  // null = deleted
        var known = new HashSet<string>(PathComparer);
        foreach (var project in solution.Projects)
        {
            foreach (var document in project.Documents)
            {
                if (document.FilePath is not { } path || !IsGameSource(path)) continue;
                known.Add(path);
                if (IsOpen(path)) continue;  // the editor's text wins
                if (!File.Exists(path))
                {
                    updates.Add((path, null));
                    continue;
                }
                var disk = ReadText(path);
                var current = await document.GetTextAsync(ct);
                if (!current.ContentEquals(disk)) updates.Add((path, disk));
            }
        }
        foreach (var project in solution.Projects)
        {
            if (project.FilePath == null) continue;
            foreach (var file in EnumerateScripts(Path.GetDirectoryName(project.FilePath)!))
                if (known.Add(file) && !IsOpen(file)) updates.Add((file, ReadText(file)));
        }
        // the generators' inputs (UI documents, maps, input / physics / action settings, audio events): the editor's
        // file watcher does not report them. A new or deleted one: the project's file list comes from the design-time
        // build, so it is loaded again; a changed one only gets its new text.
        var inputs = EnumerateGeneratorInputs();
        if (!inputs.SetEquals(_generatorInputs))
        {
            await LoadAsync(ct);
            Changed?.Invoke();
            return true;
        }
        var additional = new List<(DocumentId Id, SourceText Text)>();
        foreach (var project in solution.Projects)
            foreach (var document in project.AdditionalDocuments)
            {
                if (document.FilePath is not { } path || !File.Exists(path)) continue;
                var disk = ReadText(path);
                if (!(await document.GetTextAsync(ct)).ContentEquals(disk)) additional.Add((document.Id, disk));
            }
        if (additional.Count > 0)
            lock (_lock)
            {
                var changed = Workspace.CurrentSolution;
                foreach (var (id, text) in additional)
                    if (changed.GetAdditionalDocument(id) != null) changed = changed.WithAdditionalDocumentText(id, text, PreservationMode.PreserveIdentity);
                Workspace.TryApplyChanges(changed);
            }
        if (updates.Count == 0)
        {
            if (additional.Count == 0) return false;
            Changed?.Invoke();
            return true;
        }
        lock (_lock)
        {
            foreach (var (path, text) in updates)
            {
                if (_open.ContainsKey(path)) continue;
                if (text == null) RemoveFile(path);
                else SetText(path, text, addIfMissing: true);
            }
        }
        Changed?.Invoke();
        return true;
    }

    /// <summary>
    /// The files Library/Engine.props gives Engine.Generators as AdditionalFiles (UiDocuments, MapNames, InputActions,
    /// PhysicsLayers, NavAgentTypes, ActionTags, InteractionTypes, AudioEvents): which of them exist right now.
    /// </summary>
    private HashSet<string> EnumerateGeneratorInputs()
    {
        var set = new HashSet<string>(PathComparer);
        void Add(string dir, string pattern)
        {
            if (!Directory.Exists(dir)) return;
            try
            {
                foreach (var f in Directory.EnumerateFiles(dir, pattern, SearchOption.AllDirectories)) set.Add(Path.GetFullPath(f));
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        string assets = Path.Combine(Root, "Assets");
        Add(assets, "*.meui");
        Add(assets, "*.meui.meta");
        Add(assets, "*.map");
        Add(Path.Combine(Root, "Audio", "Events"), "*.audioevent.meta");
        Add(Path.Combine(Root, "Audio", "Events"), "*.audioevent");
        foreach (string settings in new[] { "Input.json", "Physics.json", "Navigation.json", "Actions.json", "Interactions.json" })
        {
            string file = Path.Combine(Root, "ProjectSettings", settings);
            if (File.Exists(file)) set.Add(file);
        }
        return set;
    }

    /// <summary>A script of the game itself (not generated, not a build folder).</summary>
    public bool IsGameSource(string path)
    {
        if (!path.EndsWith(".cs", StringComparison.OrdinalIgnoreCase)) return false;
        var comparison = OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;
        string root = Root.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar) + Path.DirectorySeparatorChar;
        if (!path.StartsWith(root, comparison)) return false;
        foreach (var part in Path.GetRelativePath(Root, path).Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar))
            if (part is "obj" or "bin" or "Library" or "Builds" or ".git") return false;
        return true;
    }

    private static IEnumerable<string> EnumerateScripts(string folder)
    {
        var stack = new Stack<string>();
        stack.Push(folder);
        while (stack.Count > 0)
        {
            string dir = stack.Pop();
            string[] files, dirs;
            try
            {
                files = Directory.GetFiles(dir, "*.cs");
                dirs = Directory.GetDirectories(dir);
            }
            catch (IOException) { continue; }
            catch (UnauthorizedAccessException) { continue; }
            foreach (var f in files) yield return f;
            foreach (var d in dirs)
                if (Path.GetFileName(d) is not ("bin" or "obj" or ".vs")) stack.Push(d);
        }
    }

    private void SetText(string path, SourceText text, bool addIfMissing)
    {
        var solution = Workspace.CurrentSolution;
        var ids = solution.GetDocumentIdsWithFilePath(path);
        if (ids.IsEmpty)
        {
            if (!addIfMissing || !path.EndsWith(".cs", StringComparison.OrdinalIgnoreCase)) return;
            var project = OwnerOf(solution, path);
            if (project == null) return;
            string relative = Path.GetRelativePath(Path.GetDirectoryName(project.FilePath!)!, Path.GetDirectoryName(path)!);
            var folders = relative.StartsWith("..", StringComparison.Ordinal) || relative == "." ? Array.Empty<string>() : relative.Split(Path.DirectorySeparatorChar);
            var document = project.AddDocument(Path.GetFileName(path), text, folders, path);
            Workspace.TryApplyChanges(document.Project.Solution);
            return;
        }
        foreach (var id in ids) solution = solution.WithDocumentText(id, text, PreservationMode.PreserveIdentity);
        Workspace.TryApplyChanges(solution);
    }

    private void RemoveFile(string path)
    {
        var solution = Workspace.CurrentSolution;
        foreach (var id in solution.GetDocumentIdsWithFilePath(path)) solution = solution.RemoveDocument(id);
        Workspace.TryApplyChanges(solution);
    }

    /// <summary>The project a new file belongs to: the one whose folder contains it most closely.</summary>
    private Project? OwnerOf(Solution solution, string path)
    {
        Project? best = null;
        int bestLength = -1;
        foreach (var project in solution.Projects)
        {
            if (project.FilePath == null) continue;
            string dir = Path.GetDirectoryName(project.FilePath)! + Path.DirectorySeparatorChar;
            if (path.StartsWith(dir, OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal) && dir.Length > bestLength)
            {
                best = project;
                bestLength = dir.Length;
            }
        }
        if (best != null) return best;
        // Packages/<id>/Scripts/<Area>/...
        string marker = Path.DirectorySeparatorChar + "Scripts" + Path.DirectorySeparatorChar;
        int i = path.IndexOf(marker, StringComparison.OrdinalIgnoreCase);
        if (i >= 0 && path.Contains(Path.DirectorySeparatorChar + "Packages" + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))
        {
            string area = path[(i + marker.Length)..].Split(Path.DirectorySeparatorChar)[0];
            return solution.Projects.FirstOrDefault(p => p.Name.Equals("Game." + area, StringComparison.OrdinalIgnoreCase));
        }
        return null;
    }

    // ------------------------------------------------------------------ engine sources

    /// <summary>The engine's C# sources, for "go to definition" on engine API (compiled lazily).</summary>
    public EngineSources EngineSources
    {
        get
        {
            lock (_lock) return _engineSources ??= new EngineSources(EngineDir);
        }
    }
}

/// <summary>Engine.Managed compiled from its sources (only for finding where a symbol is declared).</summary>
internal sealed class EngineSources
{
    private readonly Lazy<Compilation?> _compilation;

    public EngineSources(string engineDir)
    {
        _compilation = new Lazy<Compilation?>(() =>
        {
            string dir = EngineLocator.EngineSourcesDir(engineDir);
            if (!Directory.Exists(dir)) return null;
            var parse = new CSharpParseOptions(LanguageVersion.Latest, DocumentationMode.Parse);
            var trees = ProjectLoader.EnumerateSources(dir).Select(f => CSharpSyntaxTree.ParseText(GameWorkspace.ReadText(f), parse, f)).ToList();
            string usings = "global using global::System; global using global::System.Collections.Generic; global using global::System.IO; global using global::System.Linq; global using global::System.Threading; global using global::System.Threading.Tasks;";
            trees.Add(CSharpSyntaxTree.ParseText(usings, parse, "GlobalUsings.g.cs"));
            string runtimeDir = Path.GetDirectoryName(typeof(object).Assembly.Location)!;
            var refs = Directory.EnumerateFiles(runtimeDir, "System*.dll").Concat(new[] { Path.Combine(runtimeDir, "netstandard.dll") })
                .Select(p => References.Metadata(p)).Where(r => r != null).Cast<MetadataReference>();
            return CSharpCompilation.Create("Engine.Managed", trees, refs,
                new CSharpCompilationOptions(OutputKind.DynamicallyLinkedLibrary, allowUnsafe: true, nullableContextOptions: NullableContextOptions.Enable));
        });
    }

    /// <summary>Source locations of an engine symbol (matched by its documentation id).</summary>
    public IReadOnlyList<Location> Find(ISymbol symbol)
    {
        var compilation = _compilation.Value;
        if (compilation == null) return Array.Empty<Location>();
        string? id = (symbol.OriginalDefinition ?? symbol).GetDocumentationCommentId();
        if (id == null) return Array.Empty<Location>();
        var found = DocumentationCommentId.GetSymbolsForDeclarationId(id, compilation);
        return found.SelectMany(s => s.Locations).Where(l => l.IsInSource).ToList();
    }
}

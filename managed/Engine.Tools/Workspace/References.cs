using System.Collections.Concurrent;
using System.Collections.Immutable;
using System.Reflection;
using System.Runtime.Loader;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Diagnostics;

namespace MultiEngine.Tools.Workspace;

/// <summary>
/// Metadata and analyzer references, shared by all projects and reused across reloads while the
/// file is unchanged. Files are read into memory, so the tool never keeps a DLL of the game or the
/// engine locked (the editor rebuilds them while the language server runs).
/// </summary>
internal static class References
{
    private static readonly ConcurrentDictionary<string, (DateTime Stamp, MetadataReference Reference)> s_metadata = new(StringComparer.OrdinalIgnoreCase);
    private static readonly ConcurrentDictionary<string, (DateTime Stamp, AnalyzerFileReference Reference)> s_analyzers = new(StringComparer.OrdinalIgnoreCase);

    public static MetadataReference? Metadata(string path, IEnumerable<string>? aliases = null, bool embedInteropTypes = false)
    {
        path = Path.GetFullPath(path);
        if (!File.Exists(path)) return null;
        DateTime stamp = File.GetLastWriteTimeUtc(path);
        MetadataReference reference;
        if (s_metadata.TryGetValue(path, out var cached) && cached.Stamp == stamp)
        {
            reference = cached.Reference;
        }
        else
        {
            try
            {
                var docs = DocumentationFor(path);
                reference = MetadataReference.CreateFromImage(File.ReadAllBytes(path), documentation: docs, filePath: path);
            }
            catch (IOException)
            {
                return cached.Reference;  // being rewritten right now: keep the old one
            }
            s_metadata[path] = (stamp, reference);
        }
        var list = aliases?.ToList();
        if ((list is { Count: > 0 }) || embedInteropTypes)
            reference = reference.WithProperties(new MetadataReferenceProperties(MetadataImageKind.Assembly, list is { Count: > 0 } ? list.ToImmutableArray() : default, embedInteropTypes));
        return reference;
    }

    /// <summary>The XML documentation next to an assembly (Foo.dll -> Foo.xml), also in a language subfolder.</summary>
    private static DocumentationProvider? DocumentationFor(string dllPath)
    {
        string xml = Path.ChangeExtension(dllPath, ".xml");
        if (File.Exists(xml)) return XmlDocumentationProvider.CreateFromFile(xml);
        return null;
    }

    public static AnalyzerFileReference? Analyzer(string path)
    {
        path = Path.GetFullPath(path);
        if (!File.Exists(path)) return null;
        DateTime stamp = File.GetLastWriteTimeUtc(path);
        if (s_analyzers.TryGetValue(path, out var cached) && cached.Stamp == stamp) return cached.Reference;
        var reference = new AnalyzerFileReference(path, new InMemoryAnalyzerLoader());
        s_analyzers[path] = (stamp, reference);
        return reference;
    }

    /// <summary>
    /// Loads each analyzer assembly from a copy in memory into its own load context (a newer
    /// build of the same file gets a new context). Roslyn itself comes from the tool's context.
    /// </summary>
    private sealed class InMemoryAnalyzerLoader : IAnalyzerAssemblyLoader
    {
        private readonly ConcurrentDictionary<string, Assembly> _loaded = new(StringComparer.OrdinalIgnoreCase);
        private readonly List<string> _dependencyFolders = new();

        public void AddDependencyLocation(string fullPath)
        {
            string? dir = Path.GetDirectoryName(fullPath);
            if (dir != null)
                lock (_dependencyFolders)
                    if (!_dependencyFolders.Contains(dir)) _dependencyFolders.Add(dir);
        }

        public Assembly LoadFromPath(string fullPath) => _loaded.GetOrAdd(fullPath, path =>
        {
            var context = new AnalyzerContext(Path.GetFileName(path), this);
            using var stream = new MemoryStream(File.ReadAllBytes(path));
            return context.LoadFromStream(stream);
        });

        private sealed class AnalyzerContext : AssemblyLoadContext
        {
            private readonly InMemoryAnalyzerLoader _owner;
            public AnalyzerContext(string name, InMemoryAnalyzerLoader owner) : base("analyzer:" + name) { _owner = owner; }

            protected override Assembly? Load(AssemblyName name)
            {
                // Roslyn, System.*: share the tool's copies (an analyzer must see the same types).
                foreach (var a in Default.Assemblies)
                    if (AssemblyName.ReferenceMatchesDefinition(name, a.GetName()))
                        return null;
                try
                {
                    var fromDefault = Default.LoadFromAssemblyName(name);
                    if (fromDefault != null) return null;
                }
                catch (FileNotFoundException) { }
                catch (FileLoadException) { }
                // a private dependency next to the analyzer
                string[] folders;
                lock (_owner._dependencyFolders) folders = _owner._dependencyFolders.ToArray();
                foreach (var folder in folders)
                {
                    string candidate = Path.Combine(folder, name.Name + ".dll");
                    if (File.Exists(candidate))
                    {
                        using var stream = new MemoryStream(File.ReadAllBytes(candidate));
                        return LoadFromStream(stream);
                    }
                }
                return null;
            }
        }
    }
}

using System.Collections.Concurrent;
using System.Collections.Immutable;
using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Diagnostics;
using MultiEngine.Tools.Lsp;
using MultiEngine.Tools.Workspace;

namespace MultiEngine.Tools.Features;

/// <summary>
/// Live errors and warnings of the open files: the compiler's plus every analyzer of the project
/// (the engine's ME rules, .NET's CA rules), with the project's .editorconfig severities. Computed
/// a moment after typing stops and after any change elsewhere (another file, a reload), so an
/// edit in Game.Shared updates the errors shown for Game.Server right away.
/// </summary>
internal sealed class DiagnosticsPublisher : IDisposable
{
    private readonly GameWorkspace _workspace;
    private readonly Positions _positions;
    private readonly DocLinks _links;
    private readonly Action<string, JsonArray> _publish;
    private readonly ConcurrentDictionary<string, string> _lastPublished = new(GameWorkspace.PathComparer);
    private readonly SemaphoreSlim _signal = new(0);
    private readonly CancellationTokenSource _stop = new();
    private volatile string? _priority;
    private int _pending;

    public DiagnosticsPublisher(GameWorkspace workspace, Positions positions, DocLinks links, Action<string, JsonArray> publish)
    {
        _workspace = workspace;
        _positions = positions;
        _links = links;
        _publish = publish;
        _workspace.Changed += () => Kick();
        _ = Task.Run(LoopAsync);
    }

    public void Dispose()
    {
        _stop.Cancel();
        _signal.Release();
    }

    /// <summary>A file changed: refresh it first, then the other open files.</summary>
    public void Touch(string path)
    {
        _priority = path;
        Kick();
    }

    public void Forget(string path)
    {
        _lastPublished.TryRemove(path, out _);
        _publish(Uris.FromPath(path), new JsonArray());
    }

    private void Kick()
    {
        Interlocked.Exchange(ref _pending, 1);
        _signal.Release();
    }

    private async Task LoopAsync()
    {
        var ct = _stop.Token;
        while (!ct.IsCancellationRequested)
        {
            try
            {
                await _signal.WaitAsync(ct);
                // wait until the edits settle (every keystroke restarts the delay)
                do
                {
                    Interlocked.Exchange(ref _pending, 0);
                    while (_signal.CurrentCount > 0) await _signal.WaitAsync(ct);
                    await Task.Delay(250, ct);
                } while (Volatile.Read(ref _pending) == 1);
                if (!_workspace.Loaded) continue;

                var open = _workspace.OpenFiles().ToList();
                if (_priority is { } first && open.Remove(first)) open.Insert(0, first);
                _priority = null;
                foreach (var path in open)
                {
                    if (Volatile.Read(ref _pending) == 1) break;  // newer edits: start over
                    var document = _workspace.GetDocument(path);
                    var items = document == null ? new JsonArray() : await ComputeAsync(document, ct);
                    string key = items.ToJsonString();
                    if (_lastPublished.TryGetValue(path, out var last) && last == key) continue;
                    _lastPublished[path] = key;
                    if (_workspace.IsOpen(path)) _publish(Uris.FromPath(path), items);
                }
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested) { return; }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"diagnostics: {ex}");
            }
        }
    }

    private async Task<JsonArray> ComputeAsync(Document document, CancellationToken ct)
    {
        var model = await document.GetSemanticModelAsync(ct);
        var text = await document.GetTextAsync(ct);
        var result = new JsonArray();
        if (model == null) return result;
        var all = model.GetDiagnostics(null, ct).Concat(await AnalyzerDiagnosticsAsync(document, model, ct));
        foreach (var d in all.OrderBy(d => d.Location.SourceSpan.Start))
        {
            if (d.Severity == DiagnosticSeverity.Hidden || d.IsSuppressed || !d.Location.IsInSource || d.Location.SourceTree != model.SyntaxTree) continue;
            result.Add(ToJson(d, text, _positions, _links));
        }
        return result;
    }

    public static JsonObject ToJson(Diagnostic d, Microsoft.CodeAnalysis.Text.SourceText text, Positions positions, DocLinks links)
    {
        var json = new JsonObject
        {
            ["range"] = positions.ToRange(text, d.Location.SourceSpan),
            ["severity"] = d.Severity switch { DiagnosticSeverity.Error => 1, DiagnosticSeverity.Warning => 2, DiagnosticSeverity.Info => 3, _ => 4 },
            ["code"] = d.Id,
            ["source"] = d.Id.StartsWith("ME", StringComparison.Ordinal) ? "Multi Engine" : d.Id.StartsWith("CS", StringComparison.Ordinal) ? "C#" : "analyzer",
            ["message"] = d.GetMessage(),
        };
        string? href = links.RuleUrl(d.Id) ?? (string.IsNullOrEmpty(d.Descriptor.HelpLinkUri) ? null : d.Descriptor.HelpLinkUri);
        if (href != null) json["codeDescription"] = new JsonObject { ["href"] = href };
        var tags = new JsonArray();
        if (d.Descriptor.CustomTags.Contains(WellKnownDiagnosticTags.Unnecessary)) tags.Add(1);
        if (d.Id is "CS0612" or "CS0618" or "CS0619") tags.Add(2);
        if (tags.Count > 0) json["tags"] = tags;
        return json;
    }

    private static readonly ConditionalWeakTable<AnalyzerReference, ImmutableArray<DiagnosticAnalyzer>> s_analyzers = new();

    /// <summary>The analyzers of a project (the engine's ME rules, .NET's CA rules), loaded once per reference.</summary>
    public static ImmutableArray<DiagnosticAnalyzer> AnalyzersOf(Project project) =>
        project.AnalyzerReferences
            .SelectMany(r => s_analyzers.GetValue(r, reference =>
            {
                try { return reference.GetAnalyzers(LanguageNames.CSharp); }
                catch (Exception ex) { Console.Error.WriteLine($"analyzer {reference.Display}: {ex.Message}"); return ImmutableArray<DiagnosticAnalyzer>.Empty; }
            }))
            .ToImmutableArray();

    /// <summary>A compilation of the project with its analyzers attached.</summary>
    public static CompilationWithAnalyzers? WithAnalyzers(Project project, Compilation compilation)
    {
        var analyzers = AnalyzersOf(project);
        if (analyzers.IsEmpty) return null;
        var options = new CompilationWithAnalyzersOptions(project.AnalyzerOptions, onAnalyzerException: null,
            concurrentAnalysis: true, logAnalyzerExecutionTime: false, reportSuppressedDiagnostics: false);
        return compilation.WithAnalyzers(analyzers, options);
    }

    /// <summary>Diagnostics of the project's analyzers for one file.</summary>
    public static async Task<ImmutableArray<Diagnostic>> AnalyzerDiagnosticsAsync(Document document, SemanticModel model, CancellationToken ct)
    {
        var withAnalyzers = WithAnalyzers(document.Project, model.Compilation);
        if (withAnalyzers == null) return ImmutableArray<Diagnostic>.Empty;
        var syntax = await withAnalyzers.GetAnalyzerSyntaxDiagnosticsAsync(model.SyntaxTree, ct);
        var semantic = await withAnalyzers.GetAnalyzerSemanticDiagnosticsAsync(model, filterSpan: null, ct);
        return syntax.AddRange(semantic);
    }
}

internal sealed class ConditionalWeakTable<TKey, TValue> where TKey : class
{
    private readonly System.Runtime.CompilerServices.ConditionalWeakTable<TKey, Box> _table = new();
    private sealed class Box { public TValue Value = default!; }

    public TValue GetValue(TKey key, Func<TKey, TValue> create) => _table.GetValue(key, k => new Box { Value = create(k) }).Value;
}

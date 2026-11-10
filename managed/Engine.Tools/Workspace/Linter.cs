using Microsoft.CodeAnalysis;
using MultiEngine.Tools.Features;

namespace MultiEngine.Tools.Workspace;

/// <summary>`Engine.Tools lint &lt;project&gt;`: the same diagnostics the editor shows, for every script.</summary>
internal static class Linter
{
    public static async Task<int> RunAsync(string projectRoot, string engineDir, bool warningsAsErrors)
    {
        using var workspace = new GameWorkspace(projectRoot, engineDir);
        await workspace.LoadAsync(CancellationToken.None);
        foreach (var warning in workspace.Warnings) Console.Error.WriteLine($"warning: {warning}");

        int errors = 0, warnings = 0;
        foreach (var project in workspace.Solution.Projects.OrderBy(p => p.Name, StringComparer.Ordinal))
        {
            foreach (var document in project.Documents.OrderBy(d => d.FilePath, StringComparer.Ordinal))
            {
                if (document.FilePath == null || !document.FilePath.StartsWith(projectRoot, StringComparison.OrdinalIgnoreCase)) continue;
                if (document.FilePath.Contains(Path.DirectorySeparatorChar + "Library" + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase)) continue;
                var model = await document.GetSemanticModelAsync();
                if (model == null) continue;
                var all = model.GetDiagnostics().Concat(await DiagnosticsPublisher.AnalyzerDiagnosticsAsync(document, model, CancellationToken.None));
                foreach (var d in all.Where(d => d.Severity >= DiagnosticSeverity.Info && !d.IsSuppressed && d.Location.SourceTree == model.SyntaxTree)
                             .OrderBy(d => d.Location.SourceSpan.Start))
                {
                    var span = d.Location.GetLineSpan();
                    string severity = d.Severity switch { DiagnosticSeverity.Error => "error", DiagnosticSeverity.Warning => "warning", _ => "info" };
                    if (d.Severity == DiagnosticSeverity.Error) errors++;
                    if (d.Severity == DiagnosticSeverity.Warning) warnings++;
                    Console.WriteLine($"{Path.GetRelativePath(projectRoot, document.FilePath)}({span.StartLinePosition.Line + 1},{span.StartLinePosition.Character + 1}): {severity} {d.Id}: {d.GetMessage()}");
                }
            }
        }
        Console.WriteLine($"{errors} error(s), {warnings} warning(s)");
        return errors > 0 || (warningsAsErrors && warnings > 0) ? 1 : 0;
    }
}

using System.Collections.Immutable;
using System.Text;
using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.FindSymbols;
using Microsoft.CodeAnalysis.Text;
using MultiEngine.Tools.Workspace;

namespace MultiEngine.Tools.Features;

/// <summary>
/// Answers for AI assistants (the editor's csharp_check / csharp_outline / csharp_find tools, through
/// the multiEngine/check, multiEngine/outline and multiEngine/find requests): the whole project at
/// once, as short lines with paths relative to the project and 1-based line numbers, so an assistant
/// reads only what it needs instead of whole files and does not have to wait for a build.
/// </summary>
internal sealed class AgentFeature
{
    private readonly FeatureContext _context;

    public AgentFeature(FeatureContext context) { _context = context; }

    private GameWorkspace Workspace => _context.Workspace;

    private string Relative(string path) => Path.GetRelativePath(Workspace.Root, path).Replace('\\', '/');

    private string Place(Location location)
    {
        var span = location.GetLineSpan();
        return $"{Relative(span.Path)}:{span.StartLinePosition.Line + 1}";
    }

    // ------------------------------------------------------------------ check

    /// <summary>
    /// Compiler + analyzer diagnostics of the game's scripts (all of them, or only <paramref name="paths"/>),
    /// without building: "Scripts/Server/A.cs:12:5: error CS0103: The name 'x' does not exist".
    /// </summary>
    public async Task<JsonNode> CheckAsync(IReadOnlyList<string>? paths, DiagnosticSeverity minimum, int max, CancellationToken ct)
    {
        await Workspace.SyncFromDiskAsync(ct);
        var solution = Workspace.Solution;
        var only = paths is { Count: > 0 } ? new HashSet<string>(paths.Select(Path.GetFullPath), GameWorkspace.PathComparer) : null;
        var found = new List<(string Path, int Line, int Column, DiagnosticSeverity Severity, string Text)>();
        var seen = new HashSet<string>();
        int files = 0;

        foreach (var project in solution.Projects.OrderBy(p => p.Name, StringComparer.Ordinal))
        {
            var documents = project.Documents
                .Where(d => d.FilePath != null && Workspace.IsGameSource(d.FilePath) && (only == null || only.Contains(d.FilePath)))
                .ToList();
            if (documents.Count == 0) continue;
            files += documents.Count;
            var compilation = await project.GetCompilationAsync(ct);
            if (compilation == null) continue;

            var diagnostics = new List<Diagnostic>();
            if (only == null)
            {
                diagnostics.AddRange(compilation.GetDiagnostics(ct));
                if (DiagnosticsPublisher.WithAnalyzers(project, compilation) is { } withAnalyzers)
                    diagnostics.AddRange(await withAnalyzers.GetAnalyzerDiagnosticsAsync(ct));
            }
            else
            {
                foreach (var document in documents)
                {
                    var model = await document.GetSemanticModelAsync(ct);
                    if (model == null) continue;
                    diagnostics.AddRange(model.GetDiagnostics(null, ct));
                    diagnostics.AddRange(await DiagnosticsPublisher.AnalyzerDiagnosticsAsync(document, model, ct));
                }
            }

            foreach (var d in diagnostics)
            {
                if (d.Severity < minimum || d.IsSuppressed || !d.Location.IsInSource) continue;
                string path = d.Location.SourceTree!.FilePath;
                if (!Workspace.IsGameSource(path) || (only != null && !only.Contains(path))) continue;
                var span = d.Location.GetLineSpan();
                string severity = d.Severity switch { DiagnosticSeverity.Error => "error", DiagnosticSeverity.Warning => "warning", _ => "info" };
                string text = $"{Relative(path)}:{span.StartLinePosition.Line + 1}:{span.StartLinePosition.Character + 1}: {severity} {d.Id}: {d.GetMessage()}";
                if (seen.Add(text)) found.Add((path, span.StartLinePosition.Line, span.StartLinePosition.Character, d.Severity, text));
            }
        }

        // errors first, then by file and line
        var ordered = found
            .OrderByDescending(f => f.Severity)
            .ThenBy(f => f.Path, StringComparer.OrdinalIgnoreCase)
            .ThenBy(f => f.Line).ThenBy(f => f.Column)
            .ToList();
        var items = new JsonArray();
        foreach (var f in ordered.Take(max)) items.Add(f.Text);
        var result = new JsonObject
        {
            ["files"] = files,
            ["errors"] = found.Count(f => f.Severity == DiagnosticSeverity.Error),
            ["warnings"] = found.Count(f => f.Severity == DiagnosticSeverity.Warning),
            ["items"] = items,
        };
        if (minimum <= DiagnosticSeverity.Info) result["infos"] = found.Count(f => f.Severity == DiagnosticSeverity.Info);
        if (ordered.Count > max) result["notShown"] = ordered.Count - max;
        if (!Workspace.Loaded) result["note"] = "The C# projects are still loading.";
        return result;
    }

    // ------------------------------------------------------------------ outline

    /// <summary>
    /// Types and members of a file with their line ranges, one per line, indented by nesting:
    /// "20-35  public override void OnTick(float dt)". Bodies are left out.
    /// </summary>
    public async Task<JsonNode> OutlineAsync(string path, bool withDocs, CancellationToken ct)
    {
        path = Path.GetFullPath(path);
        if (!File.Exists(path)) throw new Lsp.RpcException(Lsp.RpcException.InvalidParams, $"{Relative(path)} does not exist");
        await Workspace.SyncFromDiskAsync(ct);
        SyntaxTree tree;
        var document = Workspace.GetDocument(path);
        if (document != null) tree = (await document.GetSyntaxTreeAsync(ct))!;
        else tree = CSharpSyntaxTree.ParseText(GameWorkspace.ReadText(path), path: path, cancellationToken: ct);
        var text = await tree.GetTextAsync(ct);
        var root = await tree.GetRootAsync(ct);

        var lines = new StringBuilder();
        lines.Append(Relative(path)).Append(" (").Append(text.Lines.Count).Append(" lines)\n");
        foreach (var member in root.ChildNodes())
            Outline(member, 0, text, withDocs, lines);
        return new JsonObject { ["text"] = lines.ToString().TrimEnd('\n') };
    }

    private static void Outline(SyntaxNode node, int depth, SourceText text, bool withDocs, StringBuilder output)
    {
        switch (node)
        {
            case FileScopedNamespaceDeclarationSyntax fileScoped:
                output.Append("namespace ").Append(fileScoped.Name).Append(";\n");
                foreach (var m in fileScoped.Members) Outline(m, depth, text, withDocs, output);
                return;
            case NamespaceDeclarationSyntax ns:
                Line(output, depth, text, ns, "namespace " + ns.Name, withDocs);
                foreach (var m in ns.Members) Outline(m, depth + 1, text, withDocs, output);
                return;
            case BaseTypeDeclarationSyntax type:
            {
                int end = type.OpenBraceToken.IsMissing ? type.Span.End : type.OpenBraceToken.SpanStart;
                Line(output, depth, text, type, Header(text, type.SpanStart, end), withDocs);
                if (type is EnumDeclarationSyntax e)
                {
                    string values = string.Join(", ", e.Members.Select(m => m.Identifier.Text + (m.EqualsValue != null ? " " + Collapse(m.EqualsValue.ToString()) : "")));
                    output.Append(' ', (depth + 1) * 2 + 9).Append(Shorten(values, 300)).Append('\n');
                }
                else if (type is TypeDeclarationSyntax t)
                {
                    foreach (var m in t.Members) Outline(m, depth + 1, text, withDocs, output);
                }
                return;
            }
            case DelegateDeclarationSyntax d:
                Line(output, depth, text, d, Header(text, d.SpanStart, d.Span.End), withDocs);
                return;
            case BaseMethodDeclarationSyntax method:
            {
                int end = method.Body?.SpanStart ?? method.ExpressionBody?.SpanStart ?? method.Span.End;
                Line(output, depth, text, method, Header(text, method.SpanStart, end), withDocs);
                return;
            }
            case BasePropertyDeclarationSyntax property:
            {
                int end = property.AccessorList?.SpanStart
                          ?? (property as PropertyDeclarationSyntax)?.ExpressionBody?.SpanStart
                          ?? (property as IndexerDeclarationSyntax)?.ExpressionBody?.SpanStart
                          ?? property.Span.End;
                string header = Header(text, property.SpanStart, end);
                if (property.AccessorList != null)
                    header += " { " + string.Concat(property.AccessorList.Accessors.Select(a => (a.Modifiers.Count > 0 ? a.Modifiers + " " : "") + a.Keyword.Text + "; ")) + "}";
                else if (property is PropertyDeclarationSyntax { ExpressionBody: not null }) header += " => ...";
                Line(output, depth, text, property, header, withDocs);
                return;
            }
            case BaseFieldDeclarationSyntax field:
                Line(output, depth, text, field, Header(text, field.SpanStart, field.Span.End), withDocs);
                return;
            case GlobalStatementSyntax:
                return;
        }
    }

    private static void Line(StringBuilder output, int depth, SourceText text, SyntaxNode node, string header, bool withDocs)
    {
        int first = text.Lines.GetLineFromPosition(node.SpanStart).LineNumber + 1;
        int last = text.Lines.GetLineFromPosition(node.Span.End).LineNumber + 1;
        string range = first == last ? first.ToString() : $"{first}-{last}";
        output.Append(range.PadRight(9)).Append(' ', depth * 2).Append(header).Append('\n');
        if (!withDocs) return;
        string? summary = Summary(node);
        if (summary != null) output.Append(' ', 9 + depth * 2 + 2).Append("// ").Append(summary).Append('\n');
    }

    // The declaration's text up to its body, on one line, comments left out.
    private static string Header(SourceText text, int start, int end)
    {
        string s = text.ToString(TextSpan.FromBounds(start, Math.Max(start, end))).Trim();
        var sb = new StringBuilder();
        foreach (var raw in s.Split('\n'))
        {
            string line = raw;
            int comment = line.IndexOf("//", StringComparison.Ordinal);
            if (comment >= 0 && line.LastIndexOf('"', comment) < 0) line = line[..comment];
            sb.Append(line).Append(' ');
        }
        string header = Collapse(sb.ToString()).TrimEnd(';', ' ');
        // a long field initializer: only its start
        return Shorten(header, 220);
    }

    private static string Collapse(string s)
    {
        var sb = new StringBuilder(s.Length);
        bool space = false;
        foreach (char c in s)
        {
            if (char.IsWhiteSpace(c))
            {
                space = true;
                continue;
            }
            if (space && sb.Length > 0) sb.Append(' ');
            space = false;
            sb.Append(c);
        }
        return sb.ToString();
    }

    private static string Shorten(string s, int max) => s.Length <= max ? s : s[..(max - 3)] + "...";

    // First sentence of the /// summary.
    private static string? Summary(SyntaxNode node)
    {
        var trivia = node.GetLeadingTrivia().Select(t => t.GetStructure()).OfType<DocumentationCommentTriviaSyntax>().FirstOrDefault();
        var summary = trivia?.Content.OfType<XmlElementSyntax>().FirstOrDefault(e => e.StartTag.Name.ToString() == "summary");
        if (summary == null) return null;
        var sb = new StringBuilder();
        foreach (var part in summary.Content)
        {
            if (part is XmlTextSyntax t) sb.Append(string.Concat(t.TextTokens.Select(x => x.Text)));
            else if (part is XmlEmptyElementSyntax empty)
                sb.Append(empty.Attributes.OfType<XmlCrefAttributeSyntax>().FirstOrDefault()?.Cref.ToString() ?? "");
            else if (part is XmlElementSyntax element) sb.Append(string.Concat(element.Content.OfType<XmlTextSyntax>().SelectMany(x => x.TextTokens).Select(x => x.Text)));
        }
        string text = Collapse(sb.ToString());
        int dot = text.IndexOf(". ", StringComparison.Ordinal);
        if (dot > 0) text = text[..(dot + 1)];
        return text.Length == 0 ? null : Shorten(text, 160);
    }

    // ------------------------------------------------------------------ find

    private static readonly SymbolDisplayFormat Display = new(
        globalNamespaceStyle: SymbolDisplayGlobalNamespaceStyle.Omitted,
        typeQualificationStyle: SymbolDisplayTypeQualificationStyle.NameAndContainingTypes,
        genericsOptions: SymbolDisplayGenericsOptions.IncludeTypeParameters,
        memberOptions: SymbolDisplayMemberOptions.IncludeContainingType | SymbolDisplayMemberOptions.IncludeParameters | SymbolDisplayMemberOptions.IncludeType,
        parameterOptions: SymbolDisplayParameterOptions.IncludeType,
        miscellaneousOptions: SymbolDisplayMiscellaneousOptions.UseSpecialTypes);

    /// <summary>
    /// Where a type or member is declared ("Spawner", "SpawnSystem.OnTick", "World.Destroy") and,
    /// with <paramref name="references"/>, every place in the game's scripts that uses it, with the
    /// line's text. Engine API (MultiEngine.*) can be searched too: its uses in the game are listed.
    /// </summary>
    public async Task<JsonNode> FindAsync(string query, bool references, int limit, CancellationToken ct)
    {
        query = query.Trim();
        if (query.Length == 0) throw new Lsp.RpcException(Lsp.RpcException.InvalidParams, "empty query");
        await Workspace.SyncFromDiskAsync(ct);
        var solution = Workspace.Solution;
        int paren = query.IndexOf('(');
        if (paren > 0) query = query[..paren];
        int dot = query.LastIndexOf('.');
        string name = dot >= 0 ? query[(dot + 1)..] : query;
        string? container = dot >= 0 ? query[..dot] : null;

        bool InContainer(ISymbol s) =>
            container == null ||
            (s.ContainingType != null && (string.Equals(s.ContainingType.Name, container, StringComparison.OrdinalIgnoreCase) ||
                                          s.ContainingType.ToDisplayString().EndsWith(container, StringComparison.OrdinalIgnoreCase))) ||
            (s.ContainingNamespace != null && s.ContainingType == null && s.ContainingNamespace.ToDisplayString().EndsWith(container, StringComparison.OrdinalIgnoreCase));

        var symbols = new List<ISymbol>();
        var seen = new HashSet<ISymbol>(SymbolEqualityComparer.Default);
        foreach (var project in solution.Projects)
        {
            foreach (var s in await SymbolFinder.FindSourceDeclarationsAsync(project, n => string.Equals(n, name, StringComparison.OrdinalIgnoreCase), SymbolFilter.TypeAndMember, ct))
                if (InContainer(s) && seen.Add(s.OriginalDefinition)) symbols.Add(s.OriginalDefinition);
        }
        bool engine = false;
        if (symbols.Count == 0)
        {
            // engine API (metadata): MultiEngine.* namespaces of the referenced assemblies
            foreach (var project in solution.Projects)
            {
                var compilation = await project.GetCompilationAsync(ct);
                if (compilation == null) continue;
                foreach (var s in EngineSymbols(compilation.GlobalNamespace, name))
                    if (InContainer(s) && seen.Add(s.OriginalDefinition)) symbols.Add(s.OriginalDefinition);
                if (symbols.Count > 0) break;
            }
            engine = symbols.Count > 0;
        }
        if (symbols.Count == 0)
        {
            // nothing by exact name: names that contain it
            foreach (var project in solution.Projects)
                foreach (var s in await SymbolFinder.FindSourceDeclarationsWithPatternAsync(project, name, SymbolFilter.TypeAndMember, ct))
                    if (seen.Add(s.OriginalDefinition) && symbols.Count < 30) symbols.Add(s.OriginalDefinition);
        }

        var output = new StringBuilder();
        if (symbols.Count == 0)
            return new JsonObject { ["text"] = $"No type or member named '{query}' in the game's scripts or the engine API. files_search finds plain text." };

        foreach (var symbol in symbols.Take(30))
        {
            var where = symbol.Locations.Where(l => l.IsInSource && Workspace.IsGameSource(l.SourceTree!.FilePath)).Select(Place).ToList();
            output.Append(Kind(symbol)).Append(' ').Append(symbol.ToDisplayString(Display));
            if (where.Count > 0) output.Append(" — ").Append(string.Join(", ", where));
            else if (engine) output.Append(" — engine API (csharp_api_search for its documentation)");
            output.Append('\n');
        }
        if (symbols.Count > 30) output.Append($"... and {symbols.Count - 30} more: be more specific (Type.Member)\n");

        if (references)
        {
            if (symbols.Count > 5) output.Append("Too many matches to list references: be more specific (Type.Member).\n");
            else
            {
                int shown = 0, total = 0;
                var texts = new Dictionary<string, SourceText>(GameWorkspace.PathComparer);
                foreach (var symbol in symbols)
                {
                    var lines = new SortedSet<(string Path, int Line)>();
                    foreach (var found in await SymbolFinder.FindReferencesAsync(symbol, solution, ct))
                        foreach (var location in found.Locations)
                        {
                            if (location.IsImplicit || !location.Location.IsInSource) continue;
                            string path = location.Location.SourceTree!.FilePath;
                            if (!Workspace.IsGameSource(path)) continue;
                            lines.Add((path, location.Location.GetLineSpan().StartLinePosition.Line));
                        }
                    total += lines.Count;
                    output.Append($"\nUses of {symbol.ToDisplayString(Display)}: {lines.Count}\n");
                    foreach (var (path, line) in lines)
                    {
                        if (shown >= limit) break;
                        shown++;
                        if (!texts.TryGetValue(path, out var text))
                        {
                            var document = Workspace.GetDocument(path);
                            text = document != null ? await document.GetTextAsync(ct) : GameWorkspace.ReadText(path);
                            texts[path] = text;
                        }
                        string code = line < text.Lines.Count ? text.Lines[line].ToString().Trim() : "";
                        output.Append($"{Relative(path)}:{line + 1}: {Shorten(code, 200)}\n");
                    }
                }
                if (total > shown) output.Append($"... {total - shown} more (raise 'limit')\n");
            }
        }
        return new JsonObject { ["text"] = output.ToString().TrimEnd('\n') };
    }

    private static string Kind(ISymbol symbol) => symbol switch
    {
        INamedTypeSymbol { TypeKind: TypeKind.Struct, IsRecord: true } => "record struct",
        INamedTypeSymbol { IsRecord: true } => "record",
        INamedTypeSymbol t => t.TypeKind.ToString().ToLowerInvariant(),
        IMethodSymbol { MethodKind: MethodKind.Constructor } => "constructor",
        IMethodSymbol => "method",
        IPropertySymbol => "property",
        IFieldSymbol { IsConst: true } => "const",
        IFieldSymbol => "field",
        IEventSymbol => "event",
        _ => symbol.Kind.ToString().ToLowerInvariant(),
    };

    private static IEnumerable<ISymbol> EngineSymbols(INamespaceSymbol global, string name)
    {
        var stack = new Stack<INamespaceOrTypeSymbol>();
        foreach (var ns in global.GetNamespaceMembers())
            if (ns.Name == "MultiEngine") stack.Push(ns);
        while (stack.Count > 0)
        {
            var current = stack.Pop();
            foreach (var member in current.GetMembers())
            {
                if (member.DeclaredAccessibility is not (Accessibility.Public or Accessibility.Protected or Accessibility.NotApplicable)) continue;
                if (string.Equals(member.Name, name, StringComparison.OrdinalIgnoreCase) && member is not INamespaceSymbol) yield return member;
                if (member is INamespaceOrTypeSymbol container) stack.Push(container);
            }
        }
    }
}

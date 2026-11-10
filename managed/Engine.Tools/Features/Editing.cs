using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Formatting;
using Microsoft.CodeAnalysis.Rename;
using Microsoft.CodeAnalysis.Text;

namespace MultiEngine.Tools.Features;

/// <summary>Rename a symbol everywhere in the game (all projects, open files and files on disk).</summary>
internal sealed class RenameFeature
{
    private readonly FeatureContext _context;

    public RenameFeature(FeatureContext context) { _context = context; }

    public async Task<JsonNode?> PrepareAsync(Document document, int position, CancellationToken ct)
    {
        var symbol = await FeatureContext.SymbolAtAsync(document, position, ct);
        if (symbol == null || !symbol.Locations.Any(l => l.IsInSource) || symbol.IsImplicitlyDeclared) return null;
        var root = await document.GetSyntaxRootAsync(ct);
        var token = root!.FindToken(position);
        if (!token.IsKind(SyntaxKind.IdentifierToken) && position > 0) token = root.FindToken(position - 1);
        if (!token.IsKind(SyntaxKind.IdentifierToken)) return null;
        var text = await document.GetTextAsync(ct);
        return new JsonObject { ["range"] = _context.Positions.ToRange(text, token.Span), ["placeholder"] = token.ValueText };
    }

    public async Task<JsonNode?> RenameAsync(Document document, int position, string newName, CancellationToken ct)
    {
        if (!SyntaxFacts.IsValidIdentifier(newName)) throw new Lsp.RpcException(Lsp.RpcException.InvalidParams, $"'{newName}' is not a valid C# name");
        var symbol = await FeatureContext.SymbolAtAsync(document, position, ct);
        if (symbol == null || !symbol.Locations.Any(l => l.IsInSource)) return null;
        var solution = document.Project.Solution;
        var renamed = await Renamer.RenameSymbolAsync(solution, symbol, new SymbolRenameOptions(), newName, ct);

        var changes = new JsonObject();
        foreach (var projectChanges in renamed.GetChanges(solution).GetProjectChanges())
        {
            foreach (var id in projectChanges.GetChangedDocuments())
            {
                var before = solution.GetDocument(id)!;
                var after = renamed.GetDocument(id)!;
                if (before.FilePath == null || !File.Exists(before.FilePath)) continue;  // generated
                var oldText = await before.GetTextAsync(ct);
                var edits = new JsonArray();
                foreach (var change in await after.GetTextChangesAsync(before, ct)) edits.Add(_context.Positions.ToTextEdit(oldText, change));
                if (edits.Count > 0) changes[Lsp.Uris.FromPath(before.FilePath)] = edits;
            }
        }
        return new JsonObject { ["changes"] = changes };
    }
}

/// <summary>Formats a file or a selection (respects .editorconfig).</summary>
internal sealed class FormattingFeature
{
    private readonly FeatureContext _context;

    public FormattingFeature(FeatureContext context) { _context = context; }

    public async Task<JsonNode> FormatAsync(Document document, TextSpan? span, CancellationToken ct)
    {
        var formatted = span is { } s
            ? await Formatter.FormatAsync(document, s, cancellationToken: ct)
            : await Formatter.FormatAsync(document, cancellationToken: ct);
        var text = await document.GetTextAsync(ct);
        var result = new JsonArray();
        foreach (var change in await formatted.GetTextChangesAsync(document, ct)) result.Add(_context.Positions.ToTextEdit(text, change));
        return result;
    }
}

/// <summary>
/// Quick fixes: "using X;" for a type or extension not found, the engine's fixes (partial for
/// components / messages), and a suggestion for a misspelled name.
/// </summary>
internal sealed class CodeActionsFeature
{
    private readonly FeatureContext _context;

    public CodeActionsFeature(FeatureContext context) { _context = context; }

    public async Task<JsonNode> ActionsAsync(Document document, TextSpan span, CancellationToken ct)
    {
        var result = new JsonArray();
        var model = await document.GetSemanticModelAsync(ct);
        var root = await document.GetSyntaxRootAsync(ct) as CompilationUnitSyntax;
        if (model == null || root == null) return result;
        var text = await document.GetTextAsync(ct);
        string uri = Lsp.Uris.FromPath(document.FilePath!);
        string lang = _context.DocLinks.Language;
        var lineSpan = text.Lines.GetLineFromPosition(span.Start).Span;
        var diagnostics = model.GetDiagnostics(lineSpan, ct)
            .Concat(await DiagnosticsPublisher.AnalyzerDiagnosticsAsync(document, model, ct))
            .Where(d => d.Location.SourceSpan.IntersectsWith(span) || d.Location.SourceSpan.IntersectsWith(lineSpan) && span.Length == 0)
            .ToList();
        var offered = new HashSet<string>();

        JsonObject Action(string title, IEnumerable<TextChange> changes, Diagnostic? diagnostic, bool preferred = false)
        {
            var edits = new JsonArray();
            foreach (var c in changes) edits.Add(_context.Positions.ToTextEdit(text, c));
            var action = new JsonObject
            {
                ["title"] = title,
                ["kind"] = "quickfix",
                ["edit"] = new JsonObject { ["changes"] = new JsonObject { [uri] = edits } },
            };
            if (preferred) action["isPreferred"] = true;
            if (diagnostic != null) action["diagnostics"] = new JsonArray(new JsonObject { ["code"] = diagnostic.Id, ["message"] = diagnostic.GetMessage() });
            return action;
        }

        foreach (var diagnostic in diagnostics)
        {
            switch (diagnostic.Id)
            {
                case "CS0246": case "CS0103": case "CS0234": case "CS1061": case "CS0117": case "CS0305": case "CS0308": case "CS0616":
                {
                    var node = root.FindNode(diagnostic.Location.SourceSpan, getInnermostNodeForTie: true);
                    string name = node switch
                    {
                        GenericNameSyntax g => g.Identifier.ValueText,
                        SimpleNameSyntax s => s.Identifier.ValueText,
                        MemberAccessExpressionSyntax m => m.Name.Identifier.ValueText,
                        QualifiedNameSyntax q => q.Right.Identifier.ValueText,
                        _ => node.ToString(),
                    };
                    if (name.EndsWith("Attribute", StringComparison.Ordinal) == false && node.Parent is AttributeSyntax) name += "Attribute";
                    bool extension = diagnostic.Id == "CS1061";
                    foreach (var ns in NamespacesDeclaring(model.Compilation, name, extension))
                    {
                        if (root.Usings.Any(u => u.Name?.ToString() == ns) || !offered.Add("using:" + ns)) continue;
                        result.Add(Action(Loc.T(lang, "Add 'using {0};'", ns), new[] { Snippets.UsingInsertion(root, ns) }, diagnostic, preferred: true));
                    }
                    if (!extension && node is SimpleNameSyntax simple)
                        foreach (var suggestion in SimilarNames(model, simple))
                            if (offered.Add("rename:" + suggestion))
                                result.Add(Action(Loc.T(lang, "Use '{0}'", suggestion), new[] { new TextChange(simple.Identifier.Span, suggestion) }, diagnostic));
                    break;
                }
                case "ME001":
                {
                    var type = root.FindNode(diagnostic.Location.SourceSpan).AncestorsAndSelf().OfType<TypeDeclarationSyntax>().FirstOrDefault();
                    if (type == null || type.Modifiers.Any(SyntaxKind.PartialKeyword) || !offered.Add("partial")) break;
                    result.Add(Action(Loc.T(lang, "Make '{0}' partial", type.Identifier.ValueText), new[] { new TextChange(new TextSpan(type.Keyword.SpanStart, 0), "partial ") }, diagnostic, preferred: true));
                    break;
                }
            }
        }
        return result;
    }

    /// <summary>Namespaces with a type (or, for extension methods, a static class with a method) of that name.</summary>
    private static IEnumerable<string> NamespacesDeclaring(Compilation compilation, string name, bool extensionMethod)
    {
        var found = new SortedSet<string>(StringComparer.Ordinal);
        var stack = new Stack<INamespaceSymbol>();
        stack.Push(compilation.GlobalNamespace);
        int visited = 0;
        while (stack.Count > 0 && visited++ < 20000)
        {
            var ns = stack.Pop();
            foreach (var member in ns.GetMembers())
            {
                if (member is INamespaceSymbol child) { stack.Push(child); continue; }
                if (member is not INamedTypeSymbol type || !compilation.IsSymbolAccessibleWithin(type, compilation.Assembly)) continue;
                if (!extensionMethod && (type.Name == name || type.Name == name + "Attribute") && !ns.IsGlobalNamespace)
                    found.Add(ns.ToDisplayString());
                if (extensionMethod && type.IsStatic && type.MightContainExtensionMethods && type.GetMembers(name).Any(m => m is IMethodSymbol { IsExtensionMethod: true }) && !ns.IsGlobalNamespace)
                    found.Add(ns.ToDisplayString());
            }
        }
        return found.Take(8);
    }

    /// <summary>Names in scope that differ by a typo or two.</summary>
    private static IEnumerable<string> SimilarNames(SemanticModel model, SimpleNameSyntax node)
    {
        string name = node.Identifier.ValueText;
        if (name.Length < 3) return Array.Empty<string>();
        var candidates = model.LookupSymbols(node.SpanStart).Select(s => s.Name).Distinct()
            .Select(n => (Name: n, Distance: Distance(n, name))).Where(c => c.Distance > 0 && c.Distance <= Math.Max(1, name.Length / 4))
            .OrderBy(c => c.Distance).ThenBy(c => c.Name, StringComparer.Ordinal).Take(3).Select(c => c.Name).ToList();
        return candidates;
    }

    private static int Distance(string a, string b)
    {
        if (Math.Abs(a.Length - b.Length) > 3) return 99;
        var d = new int[a.Length + 1, b.Length + 1];
        for (int i = 0; i <= a.Length; i++) d[i, 0] = i;
        for (int j = 0; j <= b.Length; j++) d[0, j] = j;
        for (int i = 1; i <= a.Length; i++)
            for (int j = 1; j <= b.Length; j++)
            {
                int cost = char.ToLowerInvariant(a[i - 1]) == char.ToLowerInvariant(b[j - 1]) ? 0 : 1;
                d[i, j] = Math.Min(Math.Min(d[i - 1, j] + 1, d[i, j - 1] + 1), d[i - 1, j - 1] + cost);
            }
        return d[a.Length, b.Length];
    }
}

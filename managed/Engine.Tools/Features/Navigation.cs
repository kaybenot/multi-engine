using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.FindSymbols;

namespace MultiEngine.Tools.Features;

/// <summary>Go to definition (also into the engine's C# sources), references, highlights, symbols.</summary>
internal sealed class NavigationFeature
{
    private readonly FeatureContext _context;

    public NavigationFeature(FeatureContext context) { _context = context; }

    public async Task<JsonNode> DefinitionAsync(Document document, int position, CancellationToken ct)
    {
        var result = new JsonArray();
        var symbol = await FeatureContext.SymbolAtAsync(document, position, ct);
        if (symbol == null) return result;
        if (symbol is IMethodSymbol { ReducedFrom: { } reduced }) symbol = reduced;
        if (symbol is IAliasSymbol alias) symbol = alias.Target;

        var solution = document.Project.Solution;
        var definition = await SymbolFinder.FindSourceDefinitionAsync(symbol, solution, ct) ?? symbol;
        var locations = definition.Locations.Where(l => l.IsInSource && File.Exists(l.SourceTree!.FilePath)).ToList();
        // partial types: the user's part, not the generated one
        if (locations.Count > 1)
        {
            var own = locations.Where(l => !IsGenerated(l.SourceTree!.FilePath)).ToList();
            if (own.Count > 0) locations = own;
        }
        if (locations.Count == 0 && Docs.ApiNames.IsEngineSymbol(symbol))
            locations = _context.Workspace.EngineSources.Find(symbol).ToList();
        foreach (var location in locations) result.Add(_context.Positions.ToLocation(location));
        return result;
    }

    private static bool IsGenerated(string path) =>
        path.EndsWith(".g.cs", StringComparison.OrdinalIgnoreCase) || path.EndsWith(".generated.cs", StringComparison.OrdinalIgnoreCase) ||
        path.Contains(Path.DirectorySeparatorChar + "obj" + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase);

    public async Task<JsonNode> ReferencesAsync(Document document, int position, bool includeDeclaration, CancellationToken ct)
    {
        var result = new JsonArray();
        var symbol = await FeatureContext.SymbolAtAsync(document, position, ct);
        if (symbol == null) return result;
        var solution = document.Project.Solution;
        var seen = new HashSet<(string, int)>();
        foreach (var reference in await SymbolFinder.FindReferencesAsync(symbol, solution, ct))
        {
            if (includeDeclaration)
                foreach (var location in reference.Definition.Locations.Where(l => l.IsInSource && File.Exists(l.SourceTree!.FilePath)))
                    if (seen.Add((location.SourceTree!.FilePath, location.SourceSpan.Start)))
                        result.Add(_context.Positions.ToLocation(location));
            foreach (var location in reference.Locations)
            {
                if (location.IsImplicit || location.IsCandidateLocation && !location.Location.IsInSource) continue;
                var loc = location.Location;
                if (!loc.IsInSource || !File.Exists(loc.SourceTree!.FilePath)) continue;
                if (seen.Add((loc.SourceTree.FilePath, loc.SourceSpan.Start))) result.Add(_context.Positions.ToLocation(loc));
            }
        }
        return result;
    }

    /// <summary>Every use of the symbol under the caret in this file (kind 3 = write, 2 = read).</summary>
    public async Task<JsonNode> HighlightsAsync(Document document, int position, CancellationToken ct)
    {
        var result = new JsonArray();
        var symbol = await FeatureContext.SymbolAtAsync(document, position, ct);
        if (symbol == null || symbol is INamespaceSymbol) return result;
        var text = await document.GetTextAsync(ct);
        var docs = System.Collections.Immutable.ImmutableHashSet.Create(document);
        foreach (var reference in await SymbolFinder.FindReferencesAsync(symbol, document.Project.Solution, docs, ct))
        {
            foreach (var location in reference.Definition.Locations)
                if (location.IsInSource && location.SourceTree == await document.GetSyntaxTreeAsync(ct))
                    result.Add(new JsonObject { ["range"] = _context.Positions.ToRange(text, location.SourceSpan), ["kind"] = 3 });
            foreach (var location in reference.Locations)
                if (location.Document.Id == document.Id && !location.IsImplicit)
                    result.Add(new JsonObject { ["range"] = _context.Positions.ToRange(text, location.Location.SourceSpan), ["kind"] = 2 });
        }
        return result;
    }

    /// <summary>The outline of a file: types and their members (hierarchical).</summary>
    public async Task<JsonNode> DocumentSymbolsAsync(Document document, CancellationToken ct)
    {
        var root = await document.GetSyntaxRootAsync(ct);
        var text = await document.GetTextAsync(ct);
        var result = new JsonArray();
        if (root == null) return result;
        foreach (var member in Members(root)) AddSymbol(result, member, text);
        return result;
    }

    private static IEnumerable<MemberDeclarationSyntax> Members(SyntaxNode node) => node switch
    {
        CompilationUnitSyntax cu => cu.Members,
        BaseNamespaceDeclarationSyntax ns => ns.Members,
        TypeDeclarationSyntax type => type.Members,
        _ => Enumerable.Empty<MemberDeclarationSyntax>(),
    };

    private void AddSymbol(JsonArray into, MemberDeclarationSyntax member, Microsoft.CodeAnalysis.Text.SourceText text)
    {
        if (member is BaseNamespaceDeclarationSyntax ns)
        {
            foreach (var m in ns.Members) AddSymbol(into, m, text);
            return;
        }
        (string name, int kind, SyntaxToken id) = member switch
        {
            ClassDeclarationSyntax c => (c.Identifier.Text, 5, c.Identifier),
            StructDeclarationSyntax s => (s.Identifier.Text, 23, s.Identifier),
            InterfaceDeclarationSyntax i => (i.Identifier.Text, 11, i.Identifier),
            RecordDeclarationSyntax r => (r.Identifier.Text, r.ClassOrStructKeyword.IsKind(SyntaxKind.StructKeyword) ? 23 : 5, r.Identifier),
            EnumDeclarationSyntax e => (e.Identifier.Text, 10, e.Identifier),
            DelegateDeclarationSyntax d => (d.Identifier.Text, 12, d.Identifier),
            MethodDeclarationSyntax m => (m.Identifier.Text + "()", 6, m.Identifier),
            ConstructorDeclarationSyntax c => (c.Identifier.Text + "()", 9, c.Identifier),
            PropertyDeclarationSyntax p => (p.Identifier.Text, 7, p.Identifier),
            EventDeclarationSyntax e => (e.Identifier.Text, 24, e.Identifier),
            FieldDeclarationSyntax f => (string.Join(", ", f.Declaration.Variables.Select(v => v.Identifier.Text)), 8, f.Declaration.Variables.First().Identifier),
            EventFieldDeclarationSyntax ef => (string.Join(", ", ef.Declaration.Variables.Select(v => v.Identifier.Text)), 24, ef.Declaration.Variables.First().Identifier),
            EnumMemberDeclarationSyntax em => (em.Identifier.Text, 22, em.Identifier),
            IndexerDeclarationSyntax ix => ("this[]", 7, ix.ThisKeyword),
            OperatorDeclarationSyntax op => ("operator " + op.OperatorToken.Text, 25, op.OperatorToken),
            _ => ("", 0, default),
        };
        if (kind == 0) return;
        var json = new JsonObject
        {
            ["name"] = name,
            ["kind"] = kind,
            ["range"] = _context.Positions.ToRange(text, member.Span),
            ["selectionRange"] = _context.Positions.ToRange(text, id.Span),
        };
        var children = new JsonArray();
        if (member is TypeDeclarationSyntax type) foreach (var m in type.Members) AddSymbol(children, m, text);
        if (member is EnumDeclarationSyntax en) foreach (var m in en.Members) AddSymbol(children, m, text);
        if (children.Count > 0) json["children"] = children;
        into.Add(json);
    }

    /// <summary>Types and members of the game whose name contains the query (Ctrl+T).</summary>
    public async Task<JsonNode> WorkspaceSymbolsAsync(string query, CancellationToken ct)
    {
        var result = new JsonArray();
        var solution = _context.Workspace.Solution;
        var seen = new HashSet<ISymbol>(SymbolEqualityComparer.Default);
        foreach (var project in solution.Projects)
        {
            var symbols = await SymbolFinder.FindSourceDeclarationsWithPatternAsync(project, query.Length == 0 ? "" : query, SymbolFilter.TypeAndMember, ct);
            foreach (var symbol in symbols)
            {
                if (!seen.Add(symbol)) continue;
                var location = symbol.Locations.FirstOrDefault(l => l.IsInSource && File.Exists(l.SourceTree!.FilePath));
                if (location == null) continue;
                result.Add(new JsonObject
                {
                    ["name"] = symbol.Name,
                    ["kind"] = symbol switch { INamedTypeSymbol { TypeKind: TypeKind.Struct } => 23, INamedTypeSymbol => 5, IMethodSymbol => 6, IPropertySymbol => 7, IFieldSymbol => 8, _ => 13 },
                    ["containerName"] = symbol.ContainingType?.Name ?? symbol.ContainingNamespace?.ToDisplayString(),
                    ["location"] = _context.Positions.ToLocation(location),
                });
                if (result.Count >= 200) return result;
            }
        }
        return result;
    }
}

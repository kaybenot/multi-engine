using Microsoft.CodeAnalysis;
using MultiEngine.Tools.Lsp;
using MultiEngine.Tools.Workspace;

namespace MultiEngine.Tools.Features;

/// <summary>The language features of one server, sharing the workspace and position conversion.</summary>
internal sealed class FeatureContext
{
    public GameWorkspace Workspace { get; }
    public Positions Positions { get; }
    public DocLinks DocLinks { get; }
    public CompletionFeature Completion { get; }
    public HoverFeature Hover { get; }
    public SignatureHelpFeature SignatureHelp { get; }
    public NavigationFeature Navigation { get; }
    public RenameFeature Rename { get; }
    public FormattingFeature Formatting { get; }
    public CodeActionsFeature CodeActions { get; }
    public SemanticTokensFeature SemanticTokens { get; }
    public AgentFeature Agent { get; }

    public FeatureContext(GameWorkspace workspace, Positions positions, DocLinks docLinks)
    {
        Workspace = workspace;
        Positions = positions;
        DocLinks = docLinks;
        Completion = new CompletionFeature(this);
        Hover = new HoverFeature(this);
        SignatureHelp = new SignatureHelpFeature(this);
        Navigation = new NavigationFeature(this);
        Rename = new RenameFeature(this);
        Formatting = new FormattingFeature(this);
        CodeActions = new CodeActionsFeature(this);
        SemanticTokens = new SemanticTokensFeature(this);
        Agent = new AgentFeature(this);
    }

    /// <summary>The symbol a position refers to (declared or used); for <c>var</c>, the inferred type.</summary>
    public static async Task<ISymbol?> SymbolAtAsync(Document document, int position, CancellationToken ct)
    {
        var model = await document.GetSemanticModelAsync(ct);
        if (model == null) return null;
        var root = await model.SyntaxTree.GetRootAsync(ct);
        var token = root.FindToken(position);
        // the caret right after an identifier ("Foo|") belongs to it
        if (position > 0 && (token.Span.Start == position || token.IsKind(Microsoft.CodeAnalysis.CSharp.SyntaxKind.None)))
        {
            var before = root.FindToken(position - 1);
            if (before.Span.End == position && IsWordToken(before)) token = before;
        }
        if (token.Parent == null) return null;

        if (token.IsKind(Microsoft.CodeAnalysis.CSharp.SyntaxKind.IdentifierToken) && token.ValueText == "var" &&
            token.Parent is Microsoft.CodeAnalysis.CSharp.Syntax.IdentifierNameSyntax { IsVar: true } varName)
            return model.GetTypeInfo(varName, ct).Type;

        var symbol = await Microsoft.CodeAnalysis.FindSymbols.SymbolFinder.FindSymbolAtPositionAsync(model, token.SpanStart, document.Project.Solution.Workspace, ct);
        if (symbol != null) return symbol;
        // a declaration name, an operator, `new`, `this`, `base`, ...
        for (var node = token.Parent; node != null; node = node.Parent)
        {
            var declared = model.GetDeclaredSymbol(node, ct);
            if (declared != null && node.Span.Contains(token.Span) && IsDeclarationName(node, token)) return declared;
            var info = model.GetSymbolInfo(node, ct);
            if (info.Symbol != null) return info.Symbol;
            if (info.CandidateSymbols.Length > 0) return info.CandidateSymbols[0];
            if (node is Microsoft.CodeAnalysis.CSharp.Syntax.StatementSyntax or Microsoft.CodeAnalysis.CSharp.Syntax.MemberDeclarationSyntax) break;
        }
        return null;
    }

    private static bool IsWordToken(SyntaxToken token) =>
        token.IsKind(Microsoft.CodeAnalysis.CSharp.SyntaxKind.IdentifierToken) || Microsoft.CodeAnalysis.CSharp.SyntaxFacts.IsKeywordKind(Microsoft.CodeAnalysis.CSharp.CSharpExtensions.Kind(token));

    private static bool IsDeclarationName(SyntaxNode node, SyntaxToken token)
    {
        // the identifier of a declaration (not something inside its body)
        foreach (var t in node.ChildTokens())
            if (t == token) return true;
        return false;
    }
}

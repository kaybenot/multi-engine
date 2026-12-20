using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using MultiEngine.Tools.Docs;
using MultiEngine.Tools.Workspace;

namespace MultiEngine.Tools.Features;

/// <summary>
/// Documentation URLs: engine API -> the generated site (bin/docs/&lt;language&gt;/api/...),
/// .NET -> Microsoft Learn, C# keywords -> the language reference, ME rules -> the rules page.
/// </summary>
internal sealed class DocLinks
{
    private readonly string _docsRoot;
    private readonly Func<string> _language;

    public string Language => _language();

    public DocLinks(string engineDir, Func<string> language)
    {
        _docsRoot = EngineLocator.DocsDir(engineDir);
        _language = language;
    }

    /// <summary>The folder of the site in the current language (the documentation is in English, so: English).</summary>
    private string? SiteDir()
    {
        foreach (var lang in new[] { _language(), "en" })
        {
            string dir = Path.Combine(_docsRoot, lang);
            if (File.Exists(Path.Combine(dir, "index.html"))) return dir;
        }
        return null;
    }

    private string? SiteUrl(string relative, string? anchor)
    {
        string? dir = SiteDir();
        if (dir == null) return null;
        string file = Path.Combine(dir, relative.Replace('/', Path.DirectorySeparatorChar));
        if (!File.Exists(file)) return null;
        return new Uri(file).AbsoluteUri + (anchor != null ? "#" + anchor : "");
    }

    public string? Url(ISymbol? symbol)
    {
        if (symbol == null) return null;
        if (ApiNames.Locate(symbol) is { } page) return SiteUrl(page.File, page.Anchor);
        return ApiNames.MicrosoftDocsUrl(symbol);
    }

    public string? RuleUrl(string diagnosticId) =>
        diagnosticId.StartsWith("ME", StringComparison.Ordinal) ? SiteUrl("manual/rules.html", diagnosticId) : null;

    public string? IndexUrl() => SiteUrl("index.html", null);

    public async Task<string?> UrlAtAsync(Document document, int position, CancellationToken ct)
    {
        var symbol = await FeatureContext.SymbolAtAsync(document, position, ct);
        if (symbol is IMethodSymbol { MethodKind: MethodKind.Constructor } ctor && ctor.ContainingType != null && ApiNames.IsEngineSymbol(ctor) &&
            ctor.ContainingType.Name.EndsWith("Attribute", StringComparison.Ordinal))
            symbol = ctor.ContainingType;  // [Component] -> the attribute's page
        if (Url(symbol) is { } url) return url;

        var root = await document.GetSyntaxRootAsync(ct);
        if (root == null) return null;
        var token = root.FindToken(Math.Max(0, position));
        if (!SyntaxFacts.IsKeywordKind(token.Kind()) && position > 0) token = root.FindToken(position - 1);
        return SyntaxFacts.IsKeywordKind(token.Kind()) ? ApiNames.KeywordUrl(token.Text) : null;
    }
}

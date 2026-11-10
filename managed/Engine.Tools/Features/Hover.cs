using System.Text;
using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using MultiEngine.Tools.Docs;

namespace MultiEngine.Tools.Features;

/// <summary>
/// Hover: the signature, what the engine makes of the symbol (component, message, system, ...),
/// the full /// documentation (summary, parameters, returns, remarks, examples) and a link to the
/// documentation page (engine API, .NET).
/// </summary>
internal sealed class HoverFeature
{
    private readonly FeatureContext _context;

    public HoverFeature(FeatureContext context) { _context = context; }

    public async Task<JsonNode?> HoverAsync(Document document, int position, CancellationToken ct)
    {
        var symbol = await FeatureContext.SymbolAtAsync(document, position, ct);
        if (symbol == null) return null;
        var model = await document.GetSemanticModelAsync(ct);
        var root = await document.GetSyntaxRootAsync(ct);
        var token = root!.FindToken(position);
        if (position > 0 && token.SpanStart == position) token = root.FindToken(position - 1);

        string lang = _context.DocLinks.Language;
        string markdown = Markdown(symbol, model, position, lang, _context.DocLinks.Url(symbol));
        var text = await document.GetTextAsync(ct);
        return new JsonObject
        {
            ["contents"] = new JsonObject { ["kind"] = "markdown", ["value"] = markdown },
            ["range"] = _context.Positions.ToRange(text, token.Span),
        };
    }

    public static string Markdown(ISymbol symbol, SemanticModel? model, int position, string lang, string? docUrl, bool includeDocs = true)
    {
        var sb = new StringBuilder();
        sb.Append("```csharp\n").Append(SymbolText.Describe(symbol, model, position)).Append("\n```\n");
        if (EngineFacts.Describe(symbol, lang) is { } fact) sb.Append('\n').Append(fact).Append('\n');
        if (includeDocs) AppendDocs(sb, symbol, lang);
        if (docUrl != null) sb.Append("\n[").Append(Loc.T(lang, "Documentation")).Append(" (F1)](").Append(docUrl).Append(")\n");
        return sb.ToString().TrimEnd();
    }

    public static void AppendDocs(StringBuilder sb, ISymbol symbol, string lang)
    {
        var target = symbol is IMethodSymbol { ReducedFrom: { } reduced } ? reduced : symbol;
        if (target is IParameterSymbol parameter && parameter.ContainingSymbol is { } owner)
        {
            // a parameter: its <param> text from the method's comment
            var ownerDoc = DocComment.For(owner);
            if (ownerDoc?.Param(parameter.Name) is { } paramText) sb.Append('\n').Append(DocRender.Markdown(paramText)).Append('\n');
            return;
        }
        var doc = DocComment.For(target.OriginalDefinition);
        if (doc == null || doc.IsEmpty) return;

        if (doc.Summary != null) sb.Append('\n').Append(DocRender.Markdown(doc.Summary)).Append('\n');
        if (doc.Value != null) sb.Append('\n').Append("**").Append(Loc.T(lang, "Value")).Append(":** ").Append(DocRender.Markdown(doc.Value)).Append('\n');

        var typeParams = doc.TypeParams.Where(p => p.Text.Value.Trim().Length > 0).ToList();
        if (typeParams.Count > 0)
        {
            sb.Append("\n**").Append(Loc.T(lang, "Type parameters")).Append("**\n");
            foreach (var (name, text) in typeParams) sb.Append("- `").Append(name).Append("` — ").Append(DocRender.Markdown(text)).Append('\n');
        }
        var parameters = doc.Params.Where(p => p.Text.Value.Trim().Length > 0).ToList();
        if (parameters.Count > 0)
        {
            sb.Append("\n**").Append(Loc.T(lang, "Parameters")).Append("**\n");
            foreach (var (name, text) in parameters) sb.Append("- `").Append(name).Append("` — ").Append(DocRender.Markdown(text)).Append('\n');
        }
        if (doc.Returns != null && doc.Returns.Value.Trim().Length > 0)
            sb.Append("\n**").Append(Loc.T(lang, "Returns")).Append(":** ").Append(DocRender.Markdown(doc.Returns)).Append('\n');
        if (doc.Exceptions.Count > 0)
        {
            sb.Append("\n**").Append(Loc.T(lang, "Exceptions")).Append("**\n");
            foreach (var (cref, text) in doc.Exceptions) sb.Append("- `").Append(DocComment.CrefDisplay(cref)).Append("` — ").Append(DocRender.Markdown(text)).Append('\n');
        }
        if (doc.Remarks != null) sb.Append("\n**").Append(Loc.T(lang, "Remarks")).Append("**\n\n").Append(DocRender.Markdown(doc.Remarks)).Append('\n');
        foreach (var example in doc.Examples) sb.Append("\n**").Append(Loc.T(lang, "Example")).Append("**\n\n").Append(DocRender.Markdown(example)).Append('\n');
    }
}

using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Classification;
using Microsoft.CodeAnalysis.Text;

namespace MultiEngine.Tools.Features;

/// <summary>
/// Semantic colors (textDocument/semanticTokens/full): what each name is — a class, a struct, a
/// method, a local, a field, an enum member — which plain syntax highlighting cannot know.
/// Uses Roslyn's classifier, the same one Visual Studio colors with.
/// </summary>
internal sealed class SemanticTokensFeature
{
    public static readonly string[] TokenTypes =
    {
        "namespace", "type", "class", "enum", "interface", "struct", "typeParameter", "parameter", "variable", "property",
        "enumMember", "event", "function", "method", "macro", "keyword", "modifier", "comment", "string", "number",
        "regexp", "operator", "delegate", "field", "constant", "label", "preprocessor", "excluded", "xmlDoc", "controlKeyword",
        "stringEscape",
    };
    public static readonly string[] TokenModifiers = { "static", "extension" };

    private static readonly Dictionary<string, int> s_types = new()
    {
        [ClassificationTypeNames.NamespaceName] = 0,
        [ClassificationTypeNames.ClassName] = 2,
        ["record class name"] = 2,
        [ClassificationTypeNames.ModuleName] = 2,
        [ClassificationTypeNames.EnumName] = 3,
        [ClassificationTypeNames.InterfaceName] = 4,
        [ClassificationTypeNames.StructName] = 5,
        ["record struct name"] = 5,
        [ClassificationTypeNames.TypeParameterName] = 6,
        [ClassificationTypeNames.ParameterName] = 7,
        [ClassificationTypeNames.LocalName] = 8,
        [ClassificationTypeNames.PropertyName] = 9,
        [ClassificationTypeNames.EnumMemberName] = 10,
        [ClassificationTypeNames.EventName] = 11,
        [ClassificationTypeNames.MethodName] = 13,
        [ClassificationTypeNames.ExtensionMethodName] = 13,
        [ClassificationTypeNames.Keyword] = 15,
        [ClassificationTypeNames.ControlKeyword] = 29,
        [ClassificationTypeNames.Comment] = 17,
        [ClassificationTypeNames.StringLiteral] = 18,
        [ClassificationTypeNames.VerbatimStringLiteral] = 18,
        [ClassificationTypeNames.StringEscapeCharacter] = 30,
        [ClassificationTypeNames.NumericLiteral] = 19,
        [ClassificationTypeNames.OperatorOverloaded] = 13,
        [ClassificationTypeNames.DelegateName] = 22,
        [ClassificationTypeNames.FieldName] = 23,
        [ClassificationTypeNames.ConstantName] = 24,
        [ClassificationTypeNames.LabelName] = 25,
        [ClassificationTypeNames.PreprocessorKeyword] = 26,
        [ClassificationTypeNames.PreprocessorText] = 26,
        [ClassificationTypeNames.ExcludedCode] = 27,
    };

    private readonly FeatureContext _context;

    public SemanticTokensFeature(FeatureContext context) { _context = context; }

    public async Task<JsonNode> TokensAsync(Document document, CancellationToken ct)
    {
        var text = await document.GetTextAsync(ct);
        var spans = await Classifier.GetClassifiedSpansAsync(document, new TextSpan(0, text.Length), ct);
        // "static symbol" is additive: it marks spans that also have their real classification
        var statics = new HashSet<TextSpan>(spans.Where(s => s.ClassificationType == ClassificationTypeNames.StaticSymbol).Select(s => s.TextSpan));
        var data = new JsonArray();
        int lastLine = 0, lastChar = 0;
        var positions = _context.Positions;
        int lastEnd = -1;
        foreach (var span in spans.OrderBy(s => s.TextSpan.Start))
        {
            int type;
            if (span.ClassificationType.StartsWith("xml doc comment", StringComparison.Ordinal)) type = 28;
            else if (!s_types.TryGetValue(span.ClassificationType, out type)) continue;
            if (span.TextSpan.Start < lastEnd) continue;  // overlapping (e.g. the escape inside a string): keep the first
            int modifiers = statics.Contains(span.TextSpan) ? 1 : 0;
            if (span.ClassificationType == ClassificationTypeNames.ExtensionMethodName) modifiers |= 2;
            lastEnd = span.TextSpan.End;

            // one token per line (comments and strings can span lines)
            int start = span.TextSpan.Start;
            while (start < span.TextSpan.End)
            {
                var line = text.Lines.GetLineFromPosition(start);
                int end = Math.Min(span.TextSpan.End, line.End);
                if (end > start)
                {
                    var from = positions.ToPosition(text, start);
                    var to = positions.ToPosition(text, end);
                    int l = (int)from["line"]!, c = (int)from["character"]!;
                    int length = (int)to["character"]! - c;
                    data.Add(JsonValue.Create(l - lastLine));
                    data.Add(JsonValue.Create(l == lastLine ? c - lastChar : c));
                    data.Add(JsonValue.Create(length));
                    data.Add(JsonValue.Create(type));
                    data.Add(JsonValue.Create(modifiers));
                    lastLine = l;
                    lastChar = c;
                }
                if (line.LineNumber + 1 >= text.Lines.Count) break;
                start = text.Lines[line.LineNumber + 1].Start;
            }
        }
        return new JsonObject { ["data"] = data };
    }
}

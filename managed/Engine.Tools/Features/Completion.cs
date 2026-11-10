using System.Collections.Immutable;
using System.Text;
using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Completion;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Tags;
using Microsoft.CodeAnalysis.Text;

namespace MultiEngine.Tools.Features;

/// <summary>
/// Completion from Roslyn's completion service (members, types, keywords, overrides, named
/// arguments, ...) plus the engine's snippets (component, system, message, event, handler, query).
/// </summary>
internal sealed class CompletionFeature
{
    private readonly FeatureContext _context;
    private readonly object _lock = new();
    private (Document Document, CompletionList List, int Id)? _last;
    private int _nextId;

    public CompletionFeature(FeatureContext context) { _context = context; }

    public async Task<JsonNode> CompleteAsync(Document document, int position, JsonNode? context, CancellationToken ct)
    {
        var service = CompletionService.GetService(document);
        var text = await document.GetTextAsync(ct);
        var items = new JsonArray();
        var result = new JsonObject { ["isIncomplete"] = false, ["items"] = items };
        if (service == null) return result;

        var trigger = CompletionTrigger.Invoke;
        if ((int?)context?["triggerKind"] == 2 && (string?)context?["triggerCharacter"] is { Length: > 0 } ch)
        {
            trigger = CompletionTrigger.CreateInsertionTrigger(ch[0]);
            if (!service.ShouldTriggerCompletion(text, position, trigger)) return result;
        }

        var list = await service.GetCompletionsAsync(document, position, trigger, cancellationToken: ct);
        int id;
        lock (_lock)
        {
            id = ++_nextId;
            _last = (document, list, id);
        }

        var positions = _context.Positions;
        var listItems = list.ItemsList;
        for (int i = 0; i < listItems.Count; i++)
        {
            var item = listItems[i];
            string label = item.DisplayTextPrefix + item.DisplayText + item.DisplayTextSuffix;
            string insert = item.Properties.TryGetValue("InsertionText", out var insertion) ? insertion : item.DisplayText;
            var json = new JsonObject
            {
                ["label"] = label,
                ["kind"] = Kind(item.Tags),
                ["sortText"] = item.SortText,
                ["filterText"] = item.FilterText,
                ["textEdit"] = new JsonObject { ["range"] = positions.ToRange(text, item.Span), ["newText"] = insert },
                ["data"] = new JsonObject { ["list"] = id, ["index"] = i, ["complex"] = item.IsComplexTextEdit || item.Tags.Contains(WellKnownTags.Snippet) },
            };
            if (item.InlineDescription.Length > 0) json["detail"] = item.InlineDescription;
            if (item.Rules.MatchPriority > MatchPriority.Default) json["preselect"] = true;
            items.Add(json);
        }

        foreach (var snippet in await Snippets.ForPositionAsync(document, position, ct))
        {
            var range = positions.ToRange(text, snippet.Span);
            var json = new JsonObject
            {
                ["label"] = snippet.Label,
                ["kind"] = 15,  // Snippet
                ["detail"] = snippet.Detail,
                ["documentation"] = new JsonObject { ["kind"] = "markdown", ["value"] = "```csharp\n" + Snippets.Preview(snippet.Body) + "\n```" },
                ["sortText"] = "~" + snippet.Label,  // after the real symbols of the same prefix
                ["filterText"] = snippet.Label,
                ["insertTextFormat"] = 2,
                ["textEdit"] = new JsonObject { ["range"] = range, ["newText"] = snippet.Body },
            };
            if (snippet.UsingEdit is { } usingEdit) json["additionalTextEdits"] = new JsonArray(positions.ToTextEdit(text, usingEdit));
            items.Add(json);
        }
        return result;
    }

    /// <summary>Description and documentation of an item of the last list.</summary>
    public async Task<JsonNode> ResolveAsync(JsonObject item, CancellationToken ct)
    {
        var found = Find(item["data"]);
        if (found == null) return item;
        var (document, completion) = found.Value;
        var service = CompletionService.GetService(document);
        if (service == null) return item;
        var description = await service.GetDescriptionAsync(document, completion, ct);
        if (description == null) return item;

        // first line = signature, the rest = documentation (summary)
        var sections = description.TaggedParts;
        var sb = new StringBuilder();
        foreach (var part in sections) sb.Append(part.Text);
        string full = sb.ToString().Replace("\r", "");
        int newline = full.IndexOf('\n');
        string signature = newline < 0 ? full : full[..newline];
        string docs = newline < 0 ? "" : full[(newline + 1)..].Trim();
        item["detail"] = signature;
        if (docs.Length > 0) item["documentation"] = new JsonObject { ["kind"] = "markdown", ["value"] = docs };
        return item;
    }

    /// <summary>
    /// The edit that accepting an item makes, computed on the current text at the current caret
    /// (the user may have typed more since the list was made). Covers what a plain insertion
    /// cannot: overrides with their bodies, partial methods, `using` directives added on top.
    /// </summary>
    public async Task<JsonNode?> EditAsync(Document document, int position, JsonNode? item, CancellationToken ct)
    {
        var service = CompletionService.GetService(document);
        if (service == null || item == null) return null;
        var text = await document.GetTextAsync(ct);
        var found = Find(item["data"]);
        CompletionItem? completion = null;
        Document target = document;

        if (found is { } f && (await f.Document.GetTextAsync(ct)).ContentEquals(text))
        {
            completion = f.Item;
            target = f.Document;
        }
        else
        {
            // re-run on the current text and pick the same item
            var list = await service.GetCompletionsAsync(document, position, CompletionTrigger.Invoke, cancellationToken: ct);
            string label = (string?)item["label"] ?? "";
            completion = list.ItemsList.FirstOrDefault(i => i.DisplayTextPrefix + i.DisplayText + i.DisplayTextSuffix == label && (found == null || i.SortText == found.Value.Item.SortText))
                         ?? list.ItemsList.FirstOrDefault(i => i.DisplayTextPrefix + i.DisplayText + i.DisplayTextSuffix == label);
        }
        if (completion == null) return null;

        var change = await service.GetChangeAsync(target, completion, commitCharacter: null, ct);
        var positions = _context.Positions;
        var edits = new JsonArray();
        var changes = change.TextChanges.IsDefaultOrEmpty ? ImmutableArray.Create(change.TextChange) : change.TextChanges;
        foreach (var c in changes) edits.Add(positions.ToTextEdit(text, c));
        var result = new JsonObject { ["edits"] = edits };
        if (change.NewPosition is int newPosition)
        {
            // NewPosition is in the text after the change
            var after = text.WithChanges(changes);
            result["caret"] = positions.ToPosition(after, newPosition);
        }
        return result;
    }

    private (Document Document, CompletionItem Item)? Find(JsonNode? data)
    {
        if (data == null) return null;
        int? listId = (int?)data["list"];
        int? index = (int?)data["index"];
        lock (_lock)
        {
            if (_last is not { } last || listId != last.Id || index is not int i || i < 0 || i >= last.List.ItemsList.Count) return null;
            return (last.Document, last.List.ItemsList[i]);
        }
    }

    private static int Kind(ImmutableArray<string> tags)
    {
        foreach (var tag in tags)
        {
            switch (tag)
            {
                case WellKnownTags.Class: return 7;
                case WellKnownTags.Structure: return 22;
                case WellKnownTags.Interface: return 8;
                case WellKnownTags.Enum: return 13;
                case WellKnownTags.EnumMember: return 20;
                case WellKnownTags.Delegate: return 7;
                case WellKnownTags.Method: return 2;
                case WellKnownTags.ExtensionMethod: return 2;
                case WellKnownTags.Property: return 10;
                case WellKnownTags.Field: return 5;
                case WellKnownTags.Event: return 23;
                case WellKnownTags.Local: return 6;
                case WellKnownTags.Parameter: return 6;
                case WellKnownTags.RangeVariable: return 6;
                case WellKnownTags.Constant: return 21;
                case WellKnownTags.Keyword: return 14;
                case WellKnownTags.Namespace: return 9;
                case WellKnownTags.TypeParameter: return 25;
                case WellKnownTags.Snippet: return 15;
                case WellKnownTags.Operator: return 24;
                case WellKnownTags.Label: return 18;
                case WellKnownTags.Module: return 9;
            }
        }
        return 1;
    }
}

/// <summary>The engine's code snippets, offered where such a declaration or statement can start.</summary>
internal static class Snippets
{
    public sealed record Snippet(string Label, string Detail, string Body, TextSpan Span, TextChange? UsingEdit);

    private enum Place { TypeLevel, MemberLevel, Statement }

    private static readonly (Place Where, string Label, string Detail, string Body, string? Only)[] s_all =
    {
        (Place.TypeLevel, "component", "[Component] struct",
            "[Component]\npublic partial struct ${1:Name} : IComponent\n{\n    [Sync(SyncMode.${2:Reliable})] public ${3:int} ${4:Value};$0\n}", null),
        (Place.TypeLevel, "event", "[Event] struct",
            "[Event]\npublic partial struct ${1:Name} : IEvent\n{\n    public EntityId Entity;$0\n}", null),
        (Place.TypeLevel, "serverrpc", "[ServerRpc] message (client -> server)",
            "[ServerRpc]\npublic partial record ${1:Name}(${2:EntityId Target});$0", null),
        (Place.TypeLevel, "clientrpc", "[ClientRpc] message (server -> clients)",
            "[ClientRpc]\npublic partial record ${1:Name}(${2:EntityId Target});$0", null),
        (Place.TypeLevel, "serversystem", "ServerSystem class",
            "public sealed class ${1:Name} : ServerSystem\n{\n    public override void OnStart()\n    {\n    }\n\n    public override void OnTick(float dt)\n    {\n        $0\n    }\n}", null),
        (Place.TypeLevel, "clientsystem", "ClientSystem class",
            "public sealed class ${1:Name} : ClientSystem\n{\n    public override void OnTick(float dt)\n    {\n        $0\n    }\n}", null),
        (Place.MemberLevel, "handler", "[Handler] message handler (server)",
            "[Handler]\nprivate void On${1:Message}(Player from, ${1:Message} msg)\n{\n    $0\n}", "ServerSystem"),
        (Place.MemberLevel, "handler", "[Handler] message handler (client)",
            "[Handler]\nprivate void On${1:Message}(${1:Message} msg)\n{\n    $0\n}", "ClientSystem"),
        (Place.MemberLevel, "eventhandler", "[Handler] event handler",
            "[Handler]\nprivate void On${1:Event}(in ${1:Event} e)\n{\n    $0\n}", "GameSystem"),
        (Place.Statement, "query", "foreach entity with a component",
            "foreach (var ${1:entity} in World.Query<${2:Component}>())\n{\n    ref var ${3:c} = ref World.Get<${2:Component}>(${1:entity});\n    $0\n}", "GameSystem"),
        (Place.Statement, "emit", "Events.Emit(...)", "Events.Emit(new ${1:Event} { $0 });", "GameSystem"),
    };

    public static async Task<IReadOnlyList<Snippet>> ForPositionAsync(Document document, int position, CancellationToken ct)
    {
        var root = await document.GetSyntaxRootAsync(ct) as CompilationUnitSyntax;
        if (root == null) return Array.Empty<Snippet>();
        var text = await document.GetTextAsync(ct);

        // the word being typed
        int start = position;
        while (start > 0 && (char.IsLetterOrDigit(text[start - 1]) || text[start - 1] == '_')) start--;
        var span = TextSpan.FromBounds(start, position);
        // not in comments, strings, or after a '.' / in an expression
        var token = root.FindToken(Math.Max(0, start - 1), findInsideTrivia: true);
        if (root.FindTrivia(Math.Max(0, start - 1)).Span.Contains(Math.Max(0, start - 1)) && IsComment(root.FindTrivia(Math.Max(0, start - 1)))) return Array.Empty<Snippet>();
        var previous = start == 0 ? default : root.FindToken(start - 1);
        if (previous.Span.End > start) previous = previous.GetPreviousToken();
        if (previous.IsKind(SyntaxKind.StringLiteralToken) && previous.Span.Contains(start)) return Array.Empty<Snippet>();
        bool statementStart = previous.IsKind(SyntaxKind.None) || previous.IsKind(SyntaxKind.OpenBraceToken) || previous.IsKind(SyntaxKind.CloseBraceToken)
                              || previous.IsKind(SyntaxKind.SemicolonToken) || previous.IsKind(SyntaxKind.CloseBracketToken);
        if (!statementStart) return Array.Empty<Snippet>();

        var node = root.FindToken(Math.Max(0, start - 1)).Parent;
        Place place = Place.TypeLevel;
        INamedTypeSymbol? containingType = null;
        for (var n = node; n != null; n = n.Parent)
        {
            if (n is BlockSyntax or ArrowExpressionClauseSyntax or AccessorListSyntax) { place = Place.Statement; break; }
            if (n is TypeDeclarationSyntax typeDecl && typeDecl.OpenBraceToken.Span.End <= start && (typeDecl.CloseBraceToken.IsMissing || start <= typeDecl.CloseBraceToken.SpanStart))
            {
                place = Place.MemberLevel;
                break;
            }
        }
        var model = await document.GetSemanticModelAsync(ct);
        if (model != null)
        {
            var typeNode = node?.AncestorsAndSelf().OfType<TypeDeclarationSyntax>().FirstOrDefault();
            if (typeNode != null) containingType = model.GetDeclaredSymbol(typeNode, ct);
        }

        string typed = text.ToString(span);
        var result = new List<Snippet>();
        TextChange? usingEdit = NeedsUsing(root) ? UsingInsertion(root) : null;
        foreach (var s in s_all)
        {
            if (s.Where != place) continue;
            if (!s.Label.StartsWith(typed, StringComparison.OrdinalIgnoreCase)) continue;
            if (s.Only != null && !(containingType != null && (containingType.Name == s.Only || EngineFacts.DerivesFrom(containingType, s.Only)))) continue;
            result.Add(new Snippet(s.Label, s.Detail, s.Body, span, usingEdit));
        }
        return result;
    }

    private static bool IsComment(SyntaxTrivia trivia) =>
        trivia.IsKind(SyntaxKind.SingleLineCommentTrivia) || trivia.IsKind(SyntaxKind.MultiLineCommentTrivia) ||
        trivia.IsKind(SyntaxKind.SingleLineDocumentationCommentTrivia) || trivia.IsKind(SyntaxKind.MultiLineDocumentationCommentTrivia);

    private static bool NeedsUsing(CompilationUnitSyntax root) =>
        !root.Usings.Any(u => u.Name?.ToString() == "MultiEngine") &&
        !root.Members.OfType<BaseNamespaceDeclarationSyntax>().Any(ns => ns.Name.ToString().StartsWith("MultiEngine", StringComparison.Ordinal));

    /// <summary>"using MultiEngine;" after the last using directive (or at the top).</summary>
    public static TextChange UsingInsertion(CompilationUnitSyntax root, string ns = "MultiEngine")
    {
        var usings = root.Usings;
        var after = usings.LastOrDefault(u => string.CompareOrdinal(u.Name?.ToString(), ns) < 0 && u.GlobalKeyword.IsKind(SyntaxKind.None));
        if (after != null) return new TextChange(new TextSpan(after.FullSpan.End, 0), $"using {ns};\n");
        if (usings.Count > 0) return new TextChange(new TextSpan(usings[0].SpanStart, 0), $"using {ns};\n");
        return new TextChange(new TextSpan(root.Members.FirstOrDefault()?.GetFirstToken().SpanStart is int p ? LineStart(root, p) : 0, 0), $"using {ns};\n\n");
    }

    private static int LineStart(CompilationUnitSyntax root, int position)
    {
        var text = root.GetText();
        return text.Lines.GetLineFromPosition(position).Start;
    }

    /// <summary>The snippet as it will look (placeholders replaced by their defaults).</summary>
    public static string Preview(string body)
    {
        var sb = new StringBuilder();
        for (int i = 0; i < body.Length; i++)
        {
            if (body[i] == '$' && i + 1 < body.Length)
            {
                if (char.IsDigit(body[i + 1]))
                {
                    i++;
                    while (i + 1 < body.Length && char.IsDigit(body[i + 1])) i++;
                    continue;
                }
                if (body[i + 1] == '{')
                {
                    int colon = body.IndexOf(':', i);
                    int close = body.IndexOf('}', i);
                    if (colon > 0 && colon < close) sb.Append(body, colon + 1, close - colon - 1);
                    i = close;
                    continue;
                }
            }
            sb.Append(body[i]);
        }
        return sb.ToString();
    }
}

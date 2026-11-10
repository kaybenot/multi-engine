using System.Text;
using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using MultiEngine.Tools.Docs;

namespace MultiEngine.Tools.Features;

/// <summary>
/// Parameter hints while typing the arguments of a call, <c>new</c>, an attribute, an indexer or
/// a generic type argument list: the overloads, the current parameter and its documentation.
/// </summary>
internal sealed class SignatureHelpFeature
{
    private readonly FeatureContext _context;

    public SignatureHelpFeature(FeatureContext context) { _context = context; }

    public async Task<JsonNode?> HelpAsync(Document document, int position, CancellationToken ct)
    {
        var model = await document.GetSemanticModelAsync(ct);
        var root = await document.GetSyntaxRootAsync(ct);
        if (model == null || root == null) return null;
        var token = root.FindToken(position);
        if (token.SpanStart >= position && position > 0) token = token.GetPreviousToken();

        for (var node = token.Parent; node != null; node = node.Parent)
        {
            if (node is StatementSyntax or MemberDeclarationSyntax and not BaseTypeDeclarationSyntax) break;
            switch (node)
            {
                case ArgumentListSyntax args when Inside(args.OpenParenToken, args.CloseParenToken, position):
                    return Build(model, node.Parent!, args.Arguments, position, ct);
                case BracketedArgumentListSyntax brackets when Inside(brackets.OpenBracketToken, brackets.CloseBracketToken, position):
                    return Build(model, node.Parent!, brackets.Arguments, position, ct);
                case AttributeArgumentListSyntax attrArgs when Inside(attrArgs.OpenParenToken, attrArgs.CloseParenToken, position):
                    return BuildAttribute(model, (AttributeSyntax)node.Parent!, attrArgs, position, ct);
                case TypeArgumentListSyntax typeArgs when Inside(typeArgs.LessThanToken, typeArgs.GreaterThanToken, position):
                    return BuildTypeArguments(model, node.Parent!, typeArgs, position, ct);
            }
        }
        return null;
    }

    private static bool Inside(SyntaxToken open, SyntaxToken close, int position) =>
        position > open.SpanStart && (close.IsMissing || position <= close.SpanStart);

    private JsonNode? Build(SemanticModel model, SyntaxNode call, SeparatedSyntaxList<ArgumentSyntax> arguments, int position, CancellationToken ct)
    {
        List<IMethodSymbol> candidates = new();
        IMethodSymbol? chosen = null;
        var info = model.GetSymbolInfo(call, ct);
        switch (call)
        {
            case InvocationExpressionSyntax invocation:
                candidates.AddRange(model.GetMemberGroup(invocation.Expression, ct).OfType<IMethodSymbol>());
                if (candidates.Count == 0 && model.GetTypeInfo(invocation.Expression, ct).Type is INamedTypeSymbol { DelegateInvokeMethod: { } invoke })
                    candidates.Add(invoke);
                break;
            case BaseObjectCreationExpressionSyntax creation:
            {
                var type = model.GetTypeInfo(creation, ct).Type as INamedTypeSymbol;
                if (type != null) candidates.AddRange(type.InstanceConstructors.Where(c => model.IsAccessible(call.SpanStart, c)));
                break;
            }
            case ConstructorInitializerSyntax initializer:
            {
                var ctor = model.GetEnclosingSymbol(initializer.SpanStart, ct) as IMethodSymbol;
                var type = initializer.IsKind(SyntaxKind.BaseConstructorInitializer) ? ctor?.ContainingType.BaseType : ctor?.ContainingType;
                if (type != null) candidates.AddRange(type.InstanceConstructors.Where(c => model.IsAccessible(call.SpanStart, c)));
                break;
            }
            case PrimaryConstructorBaseTypeSyntax primary:
            {
                if (model.GetTypeInfo(primary.Type, ct).Type is INamedTypeSymbol type) candidates.AddRange(type.InstanceConstructors.Where(c => model.IsAccessible(call.SpanStart, c)));
                break;
            }
            case ElementAccessExpressionSyntax element:
            {
                if (model.GetTypeInfo(element.Expression, ct).Type is { } type)
                    candidates.AddRange(type.GetMembers().OfType<IPropertySymbol>().Where(p => p.IsIndexer && p.GetMethod != null).Select(p => p.GetMethod!));
                break;
            }
        }
        chosen = info.Symbol as IMethodSymbol;
        if (chosen is { MethodKind: MethodKind.PropertyGet } && candidates.Count == 0) candidates.Add(chosen);
        candidates = candidates.Distinct(SymbolEqualityComparer.Default).Cast<IMethodSymbol>().ToList();
        if (candidates.Count == 0) return null;

        int argIndex = ArgumentIndex(arguments, position);
        string? namedArg = argIndex < arguments.Count ? arguments[argIndex].NameColon?.Name.Identifier.ValueText : null;
        int active = chosen != null ? candidates.FindIndex(c => SymbolEqualityComparer.Default.Equals(c, chosen.OriginalDefinition) || SymbolEqualityComparer.Default.Equals(c, chosen)) : -1;
        if (active < 0) active = Math.Max(0, candidates.FindIndex(c => c.Parameters.Length > argIndex || c.Parameters.LastOrDefault()?.IsParams == true));
        return Result(model, call.SpanStart, candidates, active, argIndex, namedArg);
    }

    private JsonNode? BuildAttribute(SemanticModel model, AttributeSyntax attribute, AttributeArgumentListSyntax args, int position, CancellationToken ct)
    {
        if (model.GetTypeInfo(attribute, ct).Type is not INamedTypeSymbol type) return null;
        var candidates = type.InstanceConstructors.Where(c => model.IsAccessible(attribute.SpanStart, c)).ToList();
        if (candidates.Count == 0) return null;
        int argIndex = 0;
        foreach (var separator in args.Arguments.GetSeparators()) if (separator.SpanStart < position) argIndex++;
        var chosen = model.GetSymbolInfo(attribute, ct).Symbol as IMethodSymbol;
        int active = chosen != null ? candidates.FindIndex(c => SymbolEqualityComparer.Default.Equals(c, chosen)) : -1;
        if (active < 0) active = Math.Max(0, candidates.FindIndex(c => c.Parameters.Length > argIndex));
        return Result(model, attribute.SpanStart, candidates, active, argIndex, null);
    }

    private JsonNode? BuildTypeArguments(SemanticModel model, SyntaxNode generic, TypeArgumentListSyntax typeArgs, int position, CancellationToken ct)
    {
        var expression = generic.Parent is InvocationExpressionSyntax inv && inv.Expression == generic ? inv.Expression : generic;
        var symbols = model.GetMemberGroup(expression, ct).OfType<IMethodSymbol>().Where(m => m.TypeParameters.Length == typeArgs.Arguments.Count).ToList();
        int argIndex = 0;
        foreach (var separator in typeArgs.Arguments.GetSeparators()) if (separator.SpanStart < position) argIndex++;
        if (symbols.Count > 0)
        {
            var signatures = new JsonArray();
            foreach (var m in symbols)
            {
                var label = new StringBuilder();
                label.Append(m.ContainingType?.Name).Append('.').Append(m.Name).Append('<');
                var parameters = new JsonArray();
                for (int i = 0; i < m.TypeParameters.Length; i++)
                {
                    if (i > 0) label.Append(", ");
                    int s = Utf(label);
                    label.Append(m.TypeParameters[i].Name);
                    parameters.Add(new JsonObject { ["label"] = new JsonArray(s, Utf(label)), ["documentation"] = TypeParamDoc(m, i) });
                }
                label.Append('>');
                signatures.Add(new JsonObject { ["label"] = label.ToString(), ["parameters"] = parameters, ["documentation"] = Summary(m) });
            }
            return new JsonObject { ["signatures"] = signatures, ["activeSignature"] = 0, ["activeParameter"] = argIndex };
        }
        if (model.GetSymbolInfo(generic, ct).CandidateSymbols.FirstOrDefault() is INamedTypeSymbol type || model.GetTypeInfo(generic, ct).Type is INamedTypeSymbol { IsGenericType: true } type2 && (type = type2) != null)
        {
            var label = new StringBuilder(type.Name).Append('<');
            var parameters = new JsonArray();
            for (int i = 0; i < type.TypeParameters.Length; i++)
            {
                if (i > 0) label.Append(", ");
                int s = Utf(label);
                label.Append(type.TypeParameters[i].Name);
                parameters.Add(new JsonObject { ["label"] = new JsonArray(s, Utf(label)) });
            }
            label.Append('>');
            return new JsonObject
            {
                ["signatures"] = new JsonArray(new JsonObject { ["label"] = label.ToString(), ["parameters"] = parameters, ["documentation"] = Summary(type) }),
                ["activeSignature"] = 0,
                ["activeParameter"] = argIndex,
            };
        }
        return null;
    }

    private static int ArgumentIndex(SeparatedSyntaxList<ArgumentSyntax> arguments, int position)
    {
        int index = 0;
        foreach (var separator in arguments.GetSeparators())
            if (separator.SpanStart < position) index++;
        return index;
    }

    private JsonNode Result(SemanticModel model, int position, List<IMethodSymbol> candidates, int active, int argIndex, string? namedArg)
    {
        var signatures = new JsonArray();
        int activeParameter = argIndex;
        for (int c = 0; c < candidates.Count; c++)
        {
            var method = candidates[c];
            var label = new StringBuilder();
            bool ctor = method.MethodKind == MethodKind.Constructor;
            if (!ctor && method.MethodKind != MethodKind.PropertyGet)
                label.Append(method.ReturnsByRef ? "ref " : method.ReturnsByRefReadonly ? "ref readonly " : "")
                     .Append(method.ReturnType.ToMinimalDisplayString(model, position, SymbolText.TypeName)).Append(' ');
            var owner = method.ContainingType;
            if (method.MethodKind == MethodKind.PropertyGet && method.AssociatedSymbol is IPropertySymbol indexer)
                label.Append(indexer.Type.ToMinimalDisplayString(model, position, SymbolText.TypeName)).Append(' ').Append(owner?.Name).Append('[');
            else
            {
                label.Append(ctor ? owner?.Name : (method.MethodKind == MethodKind.DelegateInvoke ? owner?.Name : $"{owner?.Name}.{method.Name}"));
                if (method.TypeParameters.Length > 0) label.Append('<').Append(string.Join(", ", method.TypeArguments.Select(t => t.ToMinimalDisplayString(model, position, SymbolText.TypeName)))).Append('>');
                label.Append('(');
            }
            var parameters = new JsonArray();
            var doc = DocComment.For(method.OriginalDefinition) ??
                      (method.MethodKind == MethodKind.PropertyGet && method.AssociatedSymbol != null ? DocComment.For(method.AssociatedSymbol) : null);
            for (int i = 0; i < method.Parameters.Length; i++)
            {
                if (i > 0) label.Append(", ");
                var p = method.Parameters[i];
                int start = Utf(label);
                label.Append(p.ToMinimalDisplayString(model, position, SymbolText.Signature));
                var json = new JsonObject { ["label"] = new JsonArray(start, Utf(label)) };
                if (doc?.Param(p.Name) is { } text)
                    json["documentation"] = new JsonObject { ["kind"] = "markdown", ["value"] = DocRender.Markdown(text) };
                parameters.Add(json);
                if (c == active && namedArg != null && p.Name == namedArg) activeParameter = i;
            }
            label.Append(method.MethodKind == MethodKind.PropertyGet ? ']' : ')');
            if (c == active && namedArg == null && method.Parameters.Length > 0 && argIndex >= method.Parameters.Length && method.Parameters[^1].IsParams)
                activeParameter = method.Parameters.Length - 1;
            var signature = new JsonObject { ["label"] = label.ToString(), ["parameters"] = parameters };
            if (doc?.Summary != null) signature["documentation"] = new JsonObject { ["kind"] = "markdown", ["value"] = DocRender.Markdown(doc.Summary) };
            signatures.Add(signature);
        }
        return new JsonObject { ["signatures"] = signatures, ["activeSignature"] = active, ["activeParameter"] = activeParameter };
    }

    // Parameter label offsets are in the client's position unit (UTF-8 bytes or UTF-16 units).
    private int Utf(StringBuilder sb) => _context.Positions.Utf8 ? Encoding.UTF8.GetByteCount(sb.ToString()) : sb.Length;

    private static JsonNode? Summary(ISymbol symbol) =>
        DocComment.For(symbol)?.Summary is { } s ? new JsonObject { ["kind"] = "markdown", ["value"] = DocRender.Markdown(s) } : null;

    private static JsonNode? TypeParamDoc(IMethodSymbol method, int index) =>
        DocComment.For(method)?.TypeParam(method.TypeParameters[index].Name) is { } t ? new JsonObject { ["kind"] = "markdown", ["value"] = DocRender.Markdown(t) } : null;
}

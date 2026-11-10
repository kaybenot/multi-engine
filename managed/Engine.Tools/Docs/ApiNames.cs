using System.Text.RegularExpressions;
using Microsoft.CodeAnalysis;

namespace MultiEngine.Tools.Docs;

/// <summary>
/// Which engine symbols get documentation pages, and the page / anchor of each. Shared by the
/// documentation generator and the language server (hover links, F1), so both always agree.
/// Both look at Engine.Managed.dll (metadata), never at its sources, for the same reason.
/// </summary>
internal static class ApiNames
{
    public const string EngineAssembly = "Engine.Managed";

    private static readonly HashSet<string> s_generated = new(StringComparer.Ordinal)
        { "ComponentName", "EventName", "GetFieldLayout", "RpcId", "RpcName", "RpcDirection", "RpcReliable", "Write", "Read" };

    /// <summary>The core's assembly or a package's (MultiEngine.Physics, MultiEngine.Rendering, ...): documented in the engine's docs.</summary>
    public static bool IsEngineSymbol(ISymbol symbol) =>
        symbol.ContainingAssembly?.Name is { } name && (name == EngineAssembly || name.StartsWith("MultiEngine.", StringComparison.Ordinal));

    public static bool IsVisible(ISymbol symbol) =>
        symbol.DeclaredAccessibility is Accessibility.Public or Accessibility.Protected or Accessibility.ProtectedOrInternal;

    /// <summary>A type or member that is part of the documented API.</summary>
    public static bool IsDocumented(ISymbol symbol)
    {
        if (!IsVisible(symbol)) return false;
        if (symbol.Name.Contains('<') || symbol.Name.Contains('$') || symbol.Name == "value__" || symbol.Name == "EqualityContract") return false;
        if (symbol.GetAttributes().Any(a => a.AttributeClass?.Name == "CompilerGeneratedAttribute")) return false;
        if (symbol is IMethodSymbol m && m.MethodKind is MethodKind.PropertyGet or MethodKind.PropertySet or MethodKind.EventAdd or MethodKind.EventRemove
                or MethodKind.EventRaise or MethodKind.StaticConstructor or MethodKind.Destructor)
            return false;
        if (symbol.ContainingType is { } t && !IsDocumented(t)) return false;
        if (symbol.GetAttributes().Any(a => a.AttributeClass?.Name == "EditorBrowsableAttribute" && a.ConstructorArguments.FirstOrDefault().Value is 1)) return false;
        // what the source generator adds to components, events and messages (documented on the interfaces)
        if (symbol.ContainingType is { TypeKind: not TypeKind.Interface } owner && s_generated.Contains(symbol.Name) &&
            owner.AllInterfaces.Any(i => i.Name is "IComponent" or "IEvent" or "IRpcMessage"))
            return false;
        // the default constructor the compiler adds (in metadata it looks declared: it just has no comment)
        if (symbol is IMethodSymbol { MethodKind: MethodKind.Constructor, Parameters.Length: 0 } ctor &&
            (ctor.IsImplicitlyDeclared || string.IsNullOrWhiteSpace(ctor.GetDocumentationCommentXml())))
            return false;
        return true;
    }

    /// <summary>The documented members of a type, in page order (kind, then name, then signature).</summary>
    public static List<ISymbol> Members(INamedTypeSymbol type) =>
        type.GetMembers().Where(m => m is not INamedTypeSymbol && IsDocumented(m))
            .OrderBy(KindOrder).ThenBy(m => m.Name, StringComparer.Ordinal).ThenBy(m => m.GetDocumentationCommentId(), StringComparer.Ordinal).ToList();

    public static int KindOrder(ISymbol member) => member switch
    {
        IFieldSymbol { ContainingType.TypeKind: TypeKind.Enum } => 0,
        IMethodSymbol { MethodKind: MethodKind.Constructor } => 1,
        IFieldSymbol { IsConst: true } => 2,
        IPropertySymbol => 3,
        IFieldSymbol => 4,
        IEventSymbol => 5,
        IMethodSymbol { MethodKind: MethodKind.Ordinary } => 6,
        IMethodSymbol { MethodKind: MethodKind.UserDefinedOperator or MethodKind.Conversion } => 7,
        _ => 8,
    };

    /// <summary>"MultiEngine.EventRange-1.Enumerator" (file name without .html).</summary>
    public static string TypePageName(INamedTypeSymbol type)
    {
        string id = type.OriginalDefinition.GetDocumentationCommentId() ?? type.ToDisplayString();
        if (id.StartsWith("T:", StringComparison.Ordinal)) id = id[2..];
        return Regex.Replace(id.Replace('`', '-'), @"[^A-Za-z0-9_.\-]", "_");
    }

    public static string TypePageFile(INamedTypeSymbol type) => "api/" + TypePageName(type) + ".html";

    /// <summary>Anchor of a member on its type's page: the name, "-2", "-3", ... for further overloads.</summary>
    public static string MemberAnchor(ISymbol member)
    {
        member = member.OriginalDefinition;
        string name = member is IMethodSymbol { MethodKind: MethodKind.Constructor } ? "ctor" : member.Name;
        name = Regex.Replace(name, @"[^A-Za-z0-9_]", "_");
        if (member.ContainingType is not { } type) return name;
        var overloads = type.GetMembers(member.Name).Where(IsDocumented)
            .OrderBy(m => m.GetDocumentationCommentId(), StringComparer.Ordinal).ToList();
        int index = overloads.FindIndex(m => SymbolEqualityComparer.Default.Equals(m, member));
        return index <= 0 ? name : $"{name}-{index + 1}";
    }

    /// <summary>The page (type) and anchor (member, or null) that document an engine symbol, or null.</summary>
    public static (string File, string? Anchor)? Locate(ISymbol symbol)
    {
        symbol = symbol.OriginalDefinition;
        if (symbol is IMethodSymbol { MethodKind: MethodKind.PropertyGet or MethodKind.PropertySet, AssociatedSymbol: { } property }) symbol = property;
        if (symbol is IMethodSymbol { ReducedFrom: { } reduced }) symbol = reduced;
        if (!IsEngineSymbol(symbol)) return null;
        if (symbol is INamedTypeSymbol type)
            return IsDocumented(type) ? (TypePageFile(type), null) : null;
        if (symbol.ContainingType is not { } container) return null;
        // members of an undocumented (internal) type, or hidden ones: at least the nearest documented type
        while (!IsDocumented(container))
        {
            if (container.ContainingType == null) return null;
            container = container.ContainingType;
        }
        return IsDocumented(symbol) && SymbolEqualityComparer.Default.Equals(symbol.ContainingType, container)
            ? (TypePageFile(container), MemberAnchor(symbol))
            : (TypePageFile(container), null);
    }

    /// <summary>Microsoft Learn page of a .NET symbol, e.g. https://learn.microsoft.com/dotnet/api/system.string.join</summary>
    public static string? MicrosoftDocsUrl(ISymbol symbol)
    {
        symbol = symbol.OriginalDefinition;
        if (symbol is IMethodSymbol { ReducedFrom: { } reduced }) symbol = reduced;
        if (symbol is IMethodSymbol { MethodKind: MethodKind.PropertyGet or MethodKind.PropertySet, AssociatedSymbol: { } property }) symbol = property;
        string? assembly = symbol.ContainingAssembly?.Name;
        if (assembly == null || !(assembly.StartsWith("System", StringComparison.Ordinal) || assembly.StartsWith("Microsoft.", StringComparison.Ordinal)
                                  || assembly is "netstandard" or "mscorlib"))
            return null;
        string? path = symbol switch
        {
            INamedTypeSymbol t => TypePath(t),
            INamespaceSymbol ns => ns.ToDisplayString(),
            IMethodSymbol { MethodKind: MethodKind.Constructor } c when c.ContainingType != null => TypePath(c.ContainingType) + ".-ctor",
            _ when symbol.ContainingType != null => TypePath(symbol.ContainingType) + "." + symbol.Name,
            _ => null,
        };
        return path == null ? null : "https://learn.microsoft.com/dotnet/api/" + path.ToLowerInvariant();

        static string TypePath(INamedTypeSymbol t)
        {
            string name = t.MetadataName.Replace('`', '-');
            string prefix = t.ContainingType != null ? TypePath(t.ContainingType) : t.ContainingNamespace?.ToDisplayString() ?? "";
            return prefix.Length == 0 ? name : prefix + "." + name;
        }
    }

    /// <summary>C# keyword pages on Microsoft Learn.</summary>
    public static string? KeywordUrl(string keyword) => keyword switch
    {
        "if" or "else" or "switch" or "case" => "https://learn.microsoft.com/dotnet/csharp/language-reference/statements/selection-statements",
        "for" or "foreach" or "while" or "do" => "https://learn.microsoft.com/dotnet/csharp/language-reference/statements/iteration-statements",
        "break" or "continue" or "return" or "goto" => "https://learn.microsoft.com/dotnet/csharp/language-reference/statements/jump-statements",
        "try" or "catch" or "finally" or "throw" => "https://learn.microsoft.com/dotnet/csharp/language-reference/statements/exception-handling-statements",
        "async" or "await" => "https://learn.microsoft.com/dotnet/csharp/language-reference/operators/await",
        "ref" or "in" or "out" or "readonly" or "static" or "const" or "sealed" or "abstract" or "virtual" or "override" or "partial"
            or "unsafe" or "fixed" or "using" or "namespace" or "class" or "struct" or "record" or "interface" or "enum" or "new"
            or "this" or "base" or "params" or "lock" or "yield" or "is" or "as" or "typeof" or "sizeof" or "nameof" or "default"
            or "public" or "private" or "protected" or "internal" or "event" or "delegate" or "operator" or "implicit" or "explicit"
            or "checked" or "unchecked" or "stackalloc" or "volatile" or "extern" or "where" or "when" or "with" or "init" or "required" or "scoped"
            => "https://learn.microsoft.com/dotnet/csharp/language-reference/keywords/" + keyword,
        _ => null,
    };
}

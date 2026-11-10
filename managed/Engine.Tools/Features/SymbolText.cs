using Microsoft.CodeAnalysis;

namespace MultiEngine.Tools.Features;

/// <summary>How symbols are shown in hovers, completion details and signature help.</summary>
internal static class SymbolText
{
    public static readonly SymbolDisplayFormat Signature = new(
        globalNamespaceStyle: SymbolDisplayGlobalNamespaceStyle.Omitted,
        typeQualificationStyle: SymbolDisplayTypeQualificationStyle.NameAndContainingTypes,
        genericsOptions: SymbolDisplayGenericsOptions.IncludeTypeParameters | SymbolDisplayGenericsOptions.IncludeTypeConstraints | SymbolDisplayGenericsOptions.IncludeVariance,
        memberOptions: SymbolDisplayMemberOptions.IncludeParameters | SymbolDisplayMemberOptions.IncludeType | SymbolDisplayMemberOptions.IncludeRef |
                       SymbolDisplayMemberOptions.IncludeContainingType | SymbolDisplayMemberOptions.IncludeConstantValue,
        delegateStyle: SymbolDisplayDelegateStyle.NameAndSignature,
        extensionMethodStyle: SymbolDisplayExtensionMethodStyle.StaticMethod,
        parameterOptions: SymbolDisplayParameterOptions.IncludeParamsRefOut | SymbolDisplayParameterOptions.IncludeType | SymbolDisplayParameterOptions.IncludeName |
                          SymbolDisplayParameterOptions.IncludeDefaultValue | SymbolDisplayParameterOptions.IncludeExtensionThis,
        propertyStyle: SymbolDisplayPropertyStyle.ShowReadWriteDescriptor,
        localOptions: SymbolDisplayLocalOptions.IncludeType | SymbolDisplayLocalOptions.IncludeRef | SymbolDisplayLocalOptions.IncludeConstantValue,
        kindOptions: SymbolDisplayKindOptions.IncludeTypeKeyword | SymbolDisplayKindOptions.IncludeNamespaceKeyword,
        miscellaneousOptions: SymbolDisplayMiscellaneousOptions.UseSpecialTypes | SymbolDisplayMiscellaneousOptions.EscapeKeywordIdentifiers |
                              SymbolDisplayMiscellaneousOptions.IncludeNullableReferenceTypeModifier | SymbolDisplayMiscellaneousOptions.AllowDefaultLiteral);

    public static readonly SymbolDisplayFormat TypeName = new(
        globalNamespaceStyle: SymbolDisplayGlobalNamespaceStyle.Omitted,
        typeQualificationStyle: SymbolDisplayTypeQualificationStyle.NameAndContainingTypes,
        genericsOptions: SymbolDisplayGenericsOptions.IncludeTypeParameters,
        miscellaneousOptions: SymbolDisplayMiscellaneousOptions.UseSpecialTypes | SymbolDisplayMiscellaneousOptions.EscapeKeywordIdentifiers |
                              SymbolDisplayMiscellaneousOptions.IncludeNullableReferenceTypeModifier);

    /// <summary>"(field) int Health.Current", "struct MultiEngine.EntityId", "ref T World.Get&lt;T&gt;(EntityId entity)".</summary>
    public static string Describe(ISymbol symbol, SemanticModel? model = null, int position = 0)
    {
        string Show(ISymbol s, SymbolDisplayFormat f) => model != null ? s.ToMinimalDisplayString(model, position, f) : s.ToDisplayString(f);
        switch (symbol)
        {
            case ILocalSymbol local: return $"({(local.IsConst ? "constant" : "local variable")}) {Show(local, Signature)}";
            case IParameterSymbol parameter: return $"(parameter) {Show(parameter, Signature)}";
            case IRangeVariableSymbol range: return $"(range variable) {range.Name}";
            case ILabelSymbol label: return $"(label) {label.Name}";
            case IDiscardSymbol discard: return $"(discard) {Show(discard.Type, TypeName)} _";
            case IFieldSymbol { ContainingType.TypeKind: TypeKind.Enum } enumMember: return $"(enum member) {Show(enumMember, Signature)}";
            case IFieldSymbol field: return $"({(field.IsConst ? "constant" : "field")}) {Show(field, Signature)}";
            case IPropertySymbol property: return $"({(property.IsIndexer ? "indexer" : "property")}) {Show(property, Signature)}";
            case IEventSymbol @event: return $"(event) {Show(@event, Signature)}";
            case IMethodSymbol { MethodKind: MethodKind.Constructor } ctor: return $"(constructor) {Show(ctor, Signature)}";
            case IMethodSymbol { MethodKind: MethodKind.LocalFunction } local: return $"(local function) {Show(local, Signature)}";
            case IMethodSymbol { IsExtensionMethod: true } ext: return $"(extension) {Show(ext.ReducedFrom ?? ext, Signature)}";
            case IMethodSymbol method: return Show(method, Signature);
            case INamedTypeSymbol type:
            {
                string kind = type.IsRecord ? (type.TypeKind == TypeKind.Struct ? "record struct" : "record") : type.TypeKind switch
                {
                    TypeKind.Class => "class",
                    TypeKind.Struct => "struct",
                    TypeKind.Interface => "interface",
                    TypeKind.Enum => "enum",
                    TypeKind.Delegate => "delegate",
                    _ => type.TypeKind.ToString().ToLowerInvariant(),
                };
                string mods = (type.IsStatic ? "static " : "") + (type.IsReadOnly && type.TypeKind == TypeKind.Struct ? "readonly " : "")
                              + (type.IsRefLikeType ? "ref " : "") + (type.IsSealed && type.TypeKind == TypeKind.Class && !type.IsStatic ? "sealed " : "")
                              + (type.IsAbstract && type.TypeKind == TypeKind.Class && !type.IsStatic ? "abstract " : "");
                string name = type.ToDisplayString(new SymbolDisplayFormat(
                    typeQualificationStyle: SymbolDisplayTypeQualificationStyle.NameAndContainingTypesAndNamespaces,
                    genericsOptions: SymbolDisplayGenericsOptions.IncludeTypeParameters | SymbolDisplayGenericsOptions.IncludeVariance,
                    miscellaneousOptions: SymbolDisplayMiscellaneousOptions.UseSpecialTypes));
                if (type.TypeKind == TypeKind.Delegate && type.DelegateInvokeMethod is { } invoke)
                    return $"delegate {Show(invoke.ReturnType, TypeName)} {name}({string.Join(", ", invoke.Parameters.Select(p => Show(p, Signature)))})";
                string bases = "";
                var list = new List<string>();
                if (type.TypeKind == TypeKind.Class && type.BaseType is { SpecialType: not SpecialType.System_Object } baseType) list.Add(Show(baseType, TypeName));
                if (type.TypeKind == TypeKind.Enum && type.EnumUnderlyingType is { SpecialType: not SpecialType.System_Int32 } underlying) list.Add(Show(underlying, TypeName));
                list.AddRange(type.Interfaces.Select(i => Show(i, TypeName)));
                if (list.Count > 0) bases = " : " + string.Join(", ", list);
                return $"{mods}{kind} {name}{bases}";
            }
            case ITypeParameterSymbol tp: return $"(type parameter) {tp.Name}";
            case INamespaceSymbol ns: return $"namespace {ns.ToDisplayString()}";
            case IAliasSymbol alias: return $"(alias) {alias.Name} = {alias.Target.ToDisplayString()}";
            default: return Show(symbol, Signature);
        }
    }
}

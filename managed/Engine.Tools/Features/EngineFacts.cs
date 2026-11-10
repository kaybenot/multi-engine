using Microsoft.CodeAnalysis;

namespace MultiEngine.Tools.Features;

/// <summary>
/// What the engine makes of a symbol, in one or two lines for the hover: a component and which of
/// its fields are replicated, a message and its direction, a system and where it runs, a handler
/// and what it handles. Works for the game's own code as well as for the engine's.
/// </summary>
internal static class EngineFacts
{
    public static bool HasAttribute(ISymbol symbol, string name) =>
        symbol.GetAttributes().Any(a => a.AttributeClass is { } c && c.Name == name && c.ContainingNamespace?.ToDisplayString() == "MultiEngine");

    public static AttributeData? Attribute(ISymbol symbol, string name) =>
        symbol.GetAttributes().FirstOrDefault(a => a.AttributeClass is { } c && c.Name == name && c.ContainingNamespace?.ToDisplayString() == "MultiEngine");

    public static bool DerivesFrom(ITypeSymbol? type, string baseName)
    {
        for (var t = type?.BaseType; t != null; t = t.BaseType)
            if (t.Name == baseName && t.ContainingNamespace?.ToDisplayString() == "MultiEngine") return true;
        return false;
    }

    public static string? SyncModeOf(IFieldSymbol field)
    {
        var sync = Attribute(field, "SyncAttribute");
        if (sync == null) return null;
        var arg = sync.ConstructorArguments.FirstOrDefault();
        if (arg.Kind == TypedConstantKind.Error || arg.Value == null) return "Unreliable";
        return arg.Type is INamedTypeSymbol { TypeKind: TypeKind.Enum } e
            ? e.GetMembers().OfType<IFieldSymbol>().FirstOrDefault(f => f.HasConstantValue && Equals(f.ConstantValue, arg.Value))?.Name ?? arg.Value.ToString()
            : arg.Value.ToString();
    }

    public static string? Describe(ISymbol symbol, string lang)
    {
        switch (symbol)
        {
            case INamedTypeSymbol type when HasAttribute(type, "ComponentAttribute"):
            {
                var fields = type.GetMembers().OfType<IFieldSymbol>().Where(f => !f.IsStatic && !f.IsImplicitlyDeclared).ToList();
                var synced = fields.Select(f => (f.Name, Mode: SyncModeOf(f))).Where(f => f.Mode != null && f.Mode != "None").ToList();
                string replication = synced.Count == 0
                    ? Loc.T(lang, "no field is replicated (server only)")
                    : Loc.T(lang, "replicated: {0}", string.Join(", ", synced.Select(f => $"`{f.Name}` ({f.Mode})")));
                return Loc.T(lang, "**Component** — data of an entity, stored in the world; {0}.", replication);
            }
            case INamedTypeSymbol type when HasAttribute(type, "EventAttribute"):
                return Loc.T(lang, "**Event** — told to the systems of the same world (`Events.Emit`, `[Handler] void On…(in T e)`); never sent over the network.");
            case INamedTypeSymbol type when HasAttribute(type, "ServerRpcAttribute"):
                return Loc.T(lang, "**Message, client → server** ({0}) — `Net.Send(...)` on a client, `[Handler] void On…(Player from, {1} msg)` on the server.",
                    Loc.T(lang, Reliable(type, "ServerRpcAttribute") ? "reliable" : "unreliable"), type.Name);
            case INamedTypeSymbol type when HasAttribute(type, "ClientRpcAttribute"):
                return Loc.T(lang, "**Message, server → clients** ({0}) — `Net.Send / SendNearby / Broadcast` on the server, `[Handler] void On…({1} msg)` on clients.",
                    Loc.T(lang, Reliable(type, "ClientRpcAttribute") ? "reliable" : "unreliable"), type.Name);
            case INamedTypeSymbol { IsAbstract: false } type when DerivesFrom(type, "ServerSystem"):
                return Loc.T(lang, "**Server system** — created automatically in every server world; runs on the authoritative server.");
            case INamedTypeSymbol { IsAbstract: false } type when DerivesFrom(type, "ClientSystem"):
                return Loc.T(lang, "**Client system** — created automatically in every client world: presentation, input, UI.");
            case IFieldSymbol field when field.ContainingType is { } owner && HasAttribute(owner, "ComponentAttribute"):
            {
                string? mode = SyncModeOf(field);
                string? quantize = Attribute(field, "QuantizeAttribute") is { } q && q.ConstructorArguments.Length == 3
                    ? Loc.T(lang, ", quantized to {0} bits in [{1}, {2}]", q.ConstructorArguments[2].Value, q.ConstructorArguments[0].Value, q.ConstructorArguments[1].Value)
                    : "";
                return mode is null or "None"
                    ? Loc.T(lang, "Component field, **not replicated** (exists only on the server, clients see the default value).")
                    : Loc.T(lang, "Component field, **replicated {0}**{1}.", mode, quantize);
            }
            case IMethodSymbol method when HasAttribute(method, "HandlerAttribute"):
            {
                var p = method.Parameters;
                if (p.Length == 1 && p[0].Type is { } t && HasAttribute(t, "EventAttribute")) return Loc.T(lang, "**Event handler** of `{0}` (called when the event is dispatched in this world).", t.Name);
                if (p.Length == 2) return Loc.T(lang, "**Message handler** (server) of `{0}`.", p[1].Type.Name);
                if (p.Length == 1) return Loc.T(lang, "**Message handler** (client) of `{0}`.", p[0].Type.Name);
                return "**Handler**";
            }
            default:
                return null;
        }
    }

    private static bool Reliable(INamedTypeSymbol type, string attribute)
    {
        var a = Attribute(type, attribute);
        var reliable = a?.NamedArguments.FirstOrDefault(n => n.Key == "Reliable");
        return reliable is not { Key: not null, Value.Value: false };
    }
}

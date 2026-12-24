using System.Collections.Immutable;
using System.Linq;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Diagnostics;
using Microsoft.CodeAnalysis.Operations;

namespace MultiEngine.Generators
{
    /// <summary>
    /// The engine's linter: gameplay code that compiles but would fail or misbehave at run time
    /// (rules ME101-ME110, see <see cref="Rules"/>). Runs wherever the generator runs: the
    /// editor's code editor (as you type), dotnet build, and any IDE.
    /// </summary>
    [DiagnosticAnalyzer(LanguageNames.CSharp)]
    public sealed class GameplayAnalyzer : DiagnosticAnalyzer
    {
        public override ImmutableArray<DiagnosticDescriptor> SupportedDiagnostics { get; } = ImmutableArray.Create(
            Rules.HandlerSignature, Rules.HandlerDirection, Rules.SendDirection, Rules.HandlerOutsideSystem, Rules.SystemConstructor,
            Rules.TooEarly, Rules.StateInSystem, Rules.SyncOutsideComponent, Rules.AsyncInSystem, Rules.UnquantizedSync);

        public override void Initialize(AnalysisContext context)
        {
            context.ConfigureGeneratedCodeAnalysis(GeneratedCodeAnalysisFlags.None);
            context.EnableConcurrentExecution();
            context.RegisterCompilationStartAction(start =>
            {
                var engine = EngineTypes.From(start.Compilation);
                if (engine == null) return;  // not a game project
                start.RegisterSymbolAction(c => AnalyzeType(c, engine), SymbolKind.NamedType);
                start.RegisterSymbolAction(c => AnalyzeMethod(c, engine), SymbolKind.Method);
                start.RegisterSymbolAction(c => AnalyzeField(c, engine), SymbolKind.Field);
                start.RegisterOperationAction(c => AnalyzeInvocation(c, engine), OperationKind.Invocation);
                start.RegisterOperationAction(c => AnalyzeMemberUse(c, engine), OperationKind.PropertyReference, OperationKind.Invocation);
                start.RegisterOperationAction(c => AnalyzeConfigureAwait(c, engine), OperationKind.Invocation);
            });
        }

        private sealed class EngineTypes
        {
            public INamedTypeSymbol GameSystem = null!, ServerSystem = null!, ClientSystem = null!, Player = null!;
            public INamedTypeSymbol Handler = null!, ServerRpc = null!, ClientRpc = null!, Event = null!, Component = null!;
            public INamedTypeSymbol? Sync, Quantize, Angle, Predicted, ServerNet, ClientNet, IEvent;

            public static EngineTypes? From(Compilation c)
            {
                INamedTypeSymbol? T(string name) => c.GetTypeByMetadataName("MultiEngine." + name);
                var t = new EngineTypes();
                var gameSystem = T("GameSystem");
                var server = T("ServerSystem");
                var client = T("ClientSystem");
                var player = T("Player");
                var handler = T("HandlerAttribute");
                var serverRpc = T("ServerRpcAttribute");
                var clientRpc = T("ClientRpcAttribute");
                var ev = T("EventAttribute");
                var component = T("ComponentAttribute");
                if (gameSystem == null || server == null || client == null || player == null || handler == null || serverRpc == null || clientRpc == null ||
                    ev == null || component == null)
                    return null;
                t.GameSystem = gameSystem; t.ServerSystem = server; t.ClientSystem = client; t.Player = player; t.Handler = handler;
                t.ServerRpc = serverRpc; t.ClientRpc = clientRpc; t.Event = ev; t.Component = component;
                t.Sync = T("SyncAttribute"); t.Quantize = T("QuantizeAttribute"); t.Angle = T("AngleAttribute");
                t.Predicted = T("PredictedAttribute");
                t.ServerNet = T("ServerNet"); t.ClientNet = T("ClientNet"); t.IEvent = T("IEvent");
                return t;
            }

            public bool Derives(ITypeSymbol? type, INamedTypeSymbol baseType)
            {
                for (var b = type?.BaseType; b != null; b = b.BaseType)
                    if (SymbolEqualityComparer.Default.Equals(b, baseType)) return true;
                return false;
            }

            public bool IsSystem(ITypeSymbol? type) => Derives(type, GameSystem);
            public static bool Has(ISymbol symbol, INamedTypeSymbol? attribute) =>
                attribute != null && symbol.GetAttributes().Any(a => SymbolEqualityComparer.Default.Equals(a.AttributeClass, attribute));

            /// <summary>"server" for [ServerRpc] (to the server), "client" for [ClientRpc], null otherwise.</summary>
            public string? MessageTarget(ITypeSymbol type) => Has(type, ServerRpc) ? "server" : Has(type, ClientRpc) ? "client" : null;

            public bool IsEvent(ITypeSymbol type) =>
                Has(type, Event) || (IEvent != null && type.AllInterfaces.Any(i => SymbolEqualityComparer.Default.Equals(i, IEvent)));
        }

        // ---------------------------------------------------------------- types

        private static void AnalyzeType(SymbolAnalysisContext context, EngineTypes engine)
        {
            var type = (INamedTypeSymbol)context.Symbol;
            if (type.TypeKind != TypeKind.Class || type.IsAbstract || !engine.IsSystem(type)) return;
            if (!(engine.Derives(type, engine.ServerSystem) || engine.Derives(type, engine.ClientSystem))) return;
            // ME105: created with the parameterless constructor
            bool creatable = type.InstanceConstructors.Any(c => c.Parameters.Length == 0 && c.DeclaredAccessibility == Accessibility.Public);
            if (!creatable && type.Locations.FirstOrDefault(l => l.IsInSource) is { } location)
                context.ReportDiagnostic(Diagnostic.Create(Rules.SystemConstructor, location, type.Name));
        }

        // ---------------------------------------------------------------- handlers

        private static void AnalyzeMethod(SymbolAnalysisContext context, EngineTypes engine)
        {
            var method = (IMethodSymbol)context.Symbol;
            var location = method.Locations.FirstOrDefault(l => l.IsInSource);
            if (location == null) return;
            var owner = method.ContainingType;

            if (!EngineTypes.Has(method, engine.Handler)) return;
            bool server = engine.Derives(owner, engine.ServerSystem);
            bool client = engine.Derives(owner, engine.ClientSystem);
            if (!server && !client)
            {
                // a handler on an abstract base system is fine if derived systems are server or client: only warn outside systems
                if (!engine.IsSystem(owner))
                    context.ReportDiagnostic(Diagnostic.Create(Rules.HandlerOutsideSystem, location, owner.Name));
                return;
            }

            string expected = server
                ? "Server handlers look like 'void Name(Player from, TMessage msg)' for a [ServerRpc] message, or 'void Name(in TEvent e)' for an [Event]"
                : "Client handlers look like 'void Name(TMessage msg)' for a [ClientRpc] message, or 'void Name(in TEvent e)' for an [Event]";
            var p = method.Parameters;
            if (!method.ReturnsVoid || method.IsGenericMethod)
            {
                context.ReportDiagnostic(Diagnostic.Create(Rules.HandlerSignature, location, expected + " (returning void, not generic)"));
                return;
            }
            // event handler: one parameter of an event type (by value or `in`)
            if (p.Length == 1 && engine.IsEvent(p[0].Type))
            {
                if (p[0].RefKind == RefKind.Out || p[0].RefKind == RefKind.Ref)
                    context.ReportDiagnostic(Diagnostic.Create(Rules.HandlerSignature, location, $"Event handlers take the event as 'in {p[0].Type.Name} e' (or by value), not '{(p[0].RefKind == RefKind.Out ? "out" : "ref")}'"));
                return;
            }
            ITypeSymbol? message = null;
            if (server)
            {
                if (p.Length == 2 && SymbolEqualityComparer.Default.Equals(p[0].Type, engine.Player)) message = p[1].Type;
            }
            else if (p.Length == 1) message = p[0].Type;

            if (message == null || message.TypeKind == TypeKind.Error)
            {
                if (message?.TypeKind != TypeKind.Error)
                    context.ReportDiagnostic(Diagnostic.Create(Rules.HandlerSignature, location, expected));
                return;
            }
            string? target = engine.MessageTarget(message);
            if (target == null)
            {
                context.ReportDiagnostic(Diagnostic.Create(Rules.HandlerSignature, location,
                    $"'{message.Name}' is not a message or an event: add [ServerRpc] / [ClientRpc] to a partial record, or [Event] to a partial struct. {expected}"));
                return;
            }
            if (server && target == "client")
                context.ReportDiagnostic(Diagnostic.Create(Rules.HandlerDirection, location, message.Name, "[ClientRpc] (server → clients)", "server systems"));
            else if (client && target == "server")
                context.ReportDiagnostic(Diagnostic.Create(Rules.HandlerDirection, location, message.Name, "[ServerRpc] (client → server)", "client systems"));
        }

        // ---------------------------------------------------------------- fields

        private static void AnalyzeField(SymbolAnalysisContext context, EngineTypes engine)
        {
            var field = (IFieldSymbol)context.Symbol;
            var location = field.Locations.FirstOrDefault(l => l.IsInSource);
            if (location == null || field.IsImplicitlyDeclared) return;
            var owner = field.ContainingType;

            // ME108: [Sync] / [Quantize] on a non-component (events: ME007 of the generator)
            if (owner.TypeKind == TypeKind.Struct && !EngineTypes.Has(owner, engine.Component) && !EngineTypes.Has(owner, engine.Event))
            {
                if (EngineTypes.Has(field, engine.Sync))
                    context.ReportDiagnostic(Diagnostic.Create(Rules.SyncOutsideComponent, location, "Sync", field.Name, owner.Name));
                if (EngineTypes.Has(field, engine.Quantize))
                    context.ReportDiagnostic(Diagnostic.Create(Rules.SyncOutsideComponent, location, "Quantize", field.Name, owner.Name));
                if (EngineTypes.Has(field, engine.Angle))
                    context.ReportDiagnostic(Diagnostic.Create(Rules.SyncOutsideComponent, location, "Angle", field.Name, owner.Name));
            }
            else if (owner.TypeKind == TypeKind.Class && (EngineTypes.Has(field, engine.Sync) || EngineTypes.Has(field, engine.Quantize)))
            {
                context.ReportDiagnostic(Diagnostic.Create(Rules.SyncOutsideComponent, location,
                    EngineTypes.Has(field, engine.Sync) ? "Sync" : "Quantize", field.Name, owner.Name));
            }

            // ME110: a float that changes often (Unreliable) and is sent in full
            if (owner.TypeKind == TypeKind.Struct && !field.IsStatic && EngineTypes.Has(owner, engine.Component) && !EngineTypes.Has(owner, engine.Predicted) &&
                IsUnreliable(field, engine) && !EngineTypes.Has(field, engine.Quantize) && !EngineTypes.Has(field, engine.Angle) && FloatBytes(field.Type) is int bytes)
                context.ReportDiagnostic(Diagnostic.Create(Rules.UnquantizedSync, location, field.Name, bytes));

            // ME107: mutable instance state in a system
            if (!field.IsStatic && !field.IsReadOnly && !field.IsConst && owner.TypeKind == TypeKind.Class && engine.IsSystem(owner) && !owner.IsAbstract)
                context.ReportDiagnostic(Diagnostic.Create(Rules.StateInSystem, location, field.Name, owner.Name));
        }

        /// <summary>[Sync] without a mode, or with SyncMode.Unreliable (1).</summary>
        private static bool IsUnreliable(IFieldSymbol field, EngineTypes engine)
        {
            var sync = field.GetAttributes().FirstOrDefault(a => engine.Sync != null && SymbolEqualityComparer.Default.Equals(a.AttributeClass, engine.Sync));
            if (sync == null) return false;
            return sync.ConstructorArguments.Length == 0 || sync.ConstructorArguments[0].Value is not { } mode ||
                   System.Convert.ToInt32(mode, System.Globalization.CultureInfo.InvariantCulture) == 1;
        }

        /// <summary>What a type [Quantize] can shorten takes on the wire without it; null for other types.</summary>
        private static int? FloatBytes(ITypeSymbol type)
        {
            if (type.SpecialType == SpecialType.System_Single) return 4;
            return type.ToDisplayString() switch { "System.Numerics.Vector3" => 12, "MultiEngine.WorldPosition" => 24, _ => null };
        }

        // ---------------------------------------------------------------- sending

        private static void AnalyzeInvocation(OperationAnalysisContext context, EngineTypes engine)
        {
            var invocation = (IInvocationOperation)context.Operation;
            var method = invocation.TargetMethod;
            if (!method.IsGenericMethod || method.TypeArguments.Length != 1) return;
            var owner = method.ContainingType;
            bool serverNet = engine.ServerNet != null && SymbolEqualityComparer.Default.Equals(owner, engine.ServerNet);
            bool clientNet = engine.ClientNet != null && SymbolEqualityComparer.Default.Equals(owner, engine.ClientNet);
            if (!serverNet && !clientNet) return;
            if (method.Name != "Send" && method.Name != "SendNearby" && method.Name != "Broadcast") return;
            var message = method.TypeArguments[0];
            string? target = engine.MessageTarget(message);
            if (serverNet && target == "server")
                context.ReportDiagnostic(Diagnostic.Create(Rules.SendDirection, invocation.Syntax.GetLocation(), message.Name, "[ServerRpc] (client → server)", "server"));
            else if (clientNet && target == "client")
                context.ReportDiagnostic(Diagnostic.Create(Rules.SendDirection, invocation.Syntax.GetLocation(), message.Name, "[ClientRpc] (server → clients)", "client"));
        }

        // ---------------------------------------------------------------- too early

        private static readonly ImmutableHashSet<string> s_lateMembers = ImmutableHashSet.Create("World", "Physics", "Events", "Net", "Input", "ClientIndex", "GetSystem", "Db", "Prefs");

        private static void AnalyzeMemberUse(OperationAnalysisContext context, EngineTypes engine)
        {
            ISymbol? member = context.Operation switch
            {
                IPropertyReferenceOperation p => p.Property,
                IInvocationOperation i => i.TargetMethod,
                _ => null,
            };
            if (member == null || !s_lateMembers.Contains(member.Name)) return;
            var declaring = member.ContainingType;
            if (!(SymbolEqualityComparer.Default.Equals(declaring, engine.GameSystem) || SymbolEqualityComparer.Default.Equals(declaring, engine.ServerSystem) ||
                  SymbolEqualityComparer.Default.Equals(declaring, engine.ClientSystem)))
                return;
            // only on the system itself (this.World), in its constructor or a field / property initializer
            var instance = context.Operation is IPropertyReferenceOperation pr ? pr.Instance : ((IInvocationOperation)context.Operation).Instance;
            if (instance is not IInstanceReferenceOperation) return;
            var where = context.ContainingSymbol;
            bool early = where is IMethodSymbol { MethodKind: MethodKind.Constructor } || where is IFieldSymbol || where is IPropertySymbol && IsInInitializer(context.Operation);
            if (early && engine.IsSystem(where.ContainingType))
                context.ReportDiagnostic(Diagnostic.Create(Rules.TooEarly, context.Operation.Syntax.GetLocation(), member.Name));
        }

        private static bool IsInInitializer(IOperation operation)
        {
            for (var o = operation; o != null; o = o.Parent)
                if (o is IPropertyInitializerOperation) return true;
            return false;
        }

        // ME109: await x.ConfigureAwait(false) in a system leaves the world's thread
        private static void AnalyzeConfigureAwait(OperationAnalysisContext context, EngineTypes engine)
        {
            var invocation = (IInvocationOperation)context.Operation;
            if (invocation.TargetMethod.Name != "ConfigureAwait" || invocation.Arguments.Length != 1) return;
            var awaitable = invocation.TargetMethod.ContainingType;
            if (awaitable?.ContainingNamespace?.ToDisplayString() != "System.Threading.Tasks") return;
            var value = invocation.Arguments[0].Value.ConstantValue;
            if (!value.HasValue || !(value.Value is bool b) || b) return;
            var type = context.ContainingSymbol?.ContainingType;
            while (type != null && !engine.IsSystem(type)) type = type.ContainingType;  // lambdas and local functions
            if (type == null) return;
            context.ReportDiagnostic(Diagnostic.Create(Rules.AsyncInSystem, invocation.Syntax.GetLocation(), type.Name));
        }
    }
}

using System.Collections.Immutable;
using Microsoft.CodeAnalysis;

namespace MultiEngine.Generators
{
    /// <summary>
    /// Every diagnostic of the engine's compile-time tooling. ME0xx come from the network code
    /// generator (the code cannot be generated), ME1xx from <see cref="GameplayAnalyzer"/> (code
    /// that compiles but would fail or misbehave at run time). They show up in the editor's code
    /// editor as you type, in `dotnet build`, in VS Code / Rider / Visual Studio, and the
    /// documentation site lists them (Engine.Tools docs reads <see cref="All"/>).
    ///
    /// Severity can be changed per project in .editorconfig, e.g. <c>dotnet_diagnostic.ME107.severity = none</c>.
    /// </summary>
    public static class Rules
    {
        private const string Category = "MultiEngine";

        // ---------------------------------------------------------------- generator (ME0xx)

        public static readonly DiagnosticDescriptor NotPartial = new DiagnosticDescriptor(
            "ME001", "Type must be partial", "'{0}' must be declared partial so the network code can be generated",
            Category, DiagnosticSeverity.Error, true,
            "Components, events and messages get generated members (layout, serialization). C# can only add members to a type declared 'partial'.");

        public static readonly DiagnosticDescriptor NestedOrGeneric = new DiagnosticDescriptor(
            "ME002", "Unsupported declaration", "'{0}' must be a top-level, non-generic type",
            Category, DiagnosticSeverity.Error, true,
            "The engine identifies components, events and messages by their full name, which must be the same on the server and every client: declare them directly in a namespace, without type parameters.");

        public static readonly DiagnosticDescriptor BadComponentField = new DiagnosticDescriptor(
            "ME003", "Unsupported component field", "Field '{0}' of type '{1}' cannot be in a component or an event: they may contain only unmanaged data such as numbers, bool, Vector3, EntityId, FixedString64, enums or unmanaged structs",
            Category, DiagnosticSeverity.Error, true,
            "Component and event data lives in native memory owned by the C++ world, so it cannot hold references to managed objects (string, arrays, classes). Use FixedString64 for short text, EntityId to point at another entity, AssetRef for assets. A Curve can be a field of the component itself, not of a struct inside it.");

        public static readonly DiagnosticDescriptor BadMessageParameter = new DiagnosticDescriptor(
            "ME004", "Unsupported message parameter", "Parameter '{0}' of type '{1}' is not supported in messages (use numbers, bool, string, Vector3, EntityId, enums, unmanaged structs or arrays of those)",
            Category, DiagnosticSeverity.Error, true,
            "Messages are serialized by generated code that knows how to write numbers, bool, string, Vector3, EntityId, AssetRef, enums, unmanaged structs and arrays of those. A Curve does not fit into a message: keep it in a component.");

        public static readonly DiagnosticDescriptor NoPrimaryConstructor = new DiagnosticDescriptor(
            "ME005", "Message needs parameters", "'{0}' must be declared with a parameter list, for example partial record {0}(EntityId Target)",
            Category, DiagnosticSeverity.Error, true,
            "A message's content is the parameter list of its record. A message without data still needs an empty list, as in partial record Ping().");

        public static readonly DiagnosticDescriptor BadQuantize = new DiagnosticDescriptor(
            "ME006", "Invalid [Quantize] / [Angle]", "[Quantize] / [Angle] on '{0}': only float and Vector3 fields can be quantized, with 1 to 32 bits and max greater than min",
            Category, DiagnosticSeverity.Error, true,
            "[Quantize(min, max, bits)] maps a float (or each axis of a Vector3) from [min, max] onto an integer of the given number of bits. [Angle] wraps the value into that range (default [-π, π), 16 bits) instead of clamping it.");

        public static readonly DiagnosticDescriptor SyncOnEvent = new DiagnosticDescriptor(
            "ME007", "[Sync] / [Quantize] on an event", "[{0}] on '{1}' has no effect: events stay in the world that emitted them (send an RPC to reach the other side)",
            Category, DiagnosticSeverity.Warning, true,
            "Events are delivered to the systems of the world that emitted them and never travel over the network, so replication attributes do nothing there.");

        // ---------------------------------------------------------------- analyzer (ME1xx)

        public static readonly DiagnosticDescriptor HandlerSignature = new DiagnosticDescriptor(
            "ME101", "Invalid [Handler] signature", "{0}",
            Category, DiagnosticSeverity.Error, true,
            "Handlers are bound by their parameters. On the server: void Name(Player from, TMessage msg) for [ServerRpc] messages. On a client: void Name(TMessage msg) for [ClientRpc] messages. On both sides: void Name(in TEvent e) for [Event]s. A handler with another shape fails when the system is created.");

        public static readonly DiagnosticDescriptor HandlerDirection = new DiagnosticDescriptor(
            "ME102", "Message handled on the wrong side", "'{0}' is a {1} message: {2} never receive it",
            Category, DiagnosticSeverity.Error, true,
            "[ServerRpc] messages go from a client to the server, so only server systems can handle them; [ClientRpc] messages go from the server to clients, so only client systems can.");

        public static readonly DiagnosticDescriptor SendDirection = new DiagnosticDescriptor(
            "ME103", "Message sent in the wrong direction", "'{0}' is a {1} message and cannot be sent by the {2} (it throws at run time)",
            Category, DiagnosticSeverity.Error, true,
            "ClientNet.Send sends [ServerRpc] messages (client to server). ServerNet.Send / SendNearby / Broadcast send [ClientRpc] messages (server to clients).");

        public static readonly DiagnosticDescriptor HandlerOutsideSystem = new DiagnosticDescriptor(
            "ME104", "[Handler] outside a system", "'{0}' is not in a ServerSystem or ClientSystem, so this handler is never called",
            Category, DiagnosticSeverity.Warning, true,
            "[Handler] methods are found on the systems the engine creates: non-abstract classes deriving from ServerSystem or ClientSystem.");

        public static readonly DiagnosticDescriptor SystemConstructor = new DiagnosticDescriptor(
            "ME105", "System cannot be created", "System '{0}' needs a public constructor without parameters; the engine skips it",
            Category, DiagnosticSeverity.Warning, true,
            "The engine creates one instance of every system per world with its parameterless constructor. A system that only has constructors with parameters is silently never created. Use OnStart for setup.");

        public static readonly DiagnosticDescriptor TooEarly = new DiagnosticDescriptor(
            "ME106", "System used before it is set up", "'{0}' is not set yet in a constructor or field initializer; use it in OnStart",
            Category, DiagnosticSeverity.Warning, true,
            "World, Net, Physics, Events, Input, Db, Prefs and GetSystem are assigned after the system is constructed. In a constructor or a field initializer they are still null; do the setup in OnStart (or OnReload after a hot reload).");

        public static readonly DiagnosticDescriptor StateInSystem = new DiagnosticDescriptor(
            "ME107", "Game state in a system field", "Field '{0}' of system '{1}' is lost on hot reload and is not replicated; keep game state in components",
            Category, DiagnosticSeverity.Info, true,
            "Systems are re-created when scripts are hot reloaded, and only component data survives. Fields of a system suit caches and settings that can be rebuilt in OnStart / OnReload; anything that is game state belongs in a component. Make the field readonly (or set the rule to none in .editorconfig) if this is intended.");

        public static readonly DiagnosticDescriptor SyncOutsideComponent = new DiagnosticDescriptor(
            "ME108", "[Sync] / [Quantize] outside a component", "[{0}] on '{1}' has no effect: '{2}' is not a [Component]",
            Category, DiagnosticSeverity.Warning, true,
            "Only fields of [Component] structs are replicated. Add [Component] (and IComponent) to the struct, or remove the attribute.");

        public static readonly DiagnosticDescriptor AsyncInSystem = new DiagnosticDescriptor(
            "ME109", "await that leaves the world's thread", "ConfigureAwait(false) in system '{0}': the code after this await runs on a thread-pool thread, where the world must not be touched",
            Category, DiagnosticSeverity.Warning, true,
            "In systems, the code after an await continues on the world's thread at the start of the next tick (server) or frame (client), so it may use World, Net and Db as usual (e.g. after await Db.LoadAsync). ConfigureAwait(false) gives that up: the rest of the method runs on a thread-pool thread, where worlds, components, the network API and the database must not be used. Remove it, or keep that code free of engine calls.");

        public static readonly DiagnosticDescriptor UnquantizedSync = new DiagnosticDescriptor(
            "ME110", "[Sync] sends every bit of a float", "'{0}' is sent in full ({1} bytes) to every player each time it changes: [Quantize(min, max, bits)] or [Angle] makes it smaller",
            Category, DiagnosticSeverity.Info, true,
            "A float that changes all the time is sent with its 32 bits every time, a Vector3 with 96, although a game rarely needs that precision. [Quantize(min, max, bits)] sends only the bits you ask for (0 to 1 in 8 bits is accurate to 0.004), and quantized numbers also go as the difference to the value the client confirmed, which is shorter again; with many entities in view this is most of what the server sends. [Angle] does the same for angles. Values outside the range are clamped, so choose it wide enough. For a value that changes rarely use SyncMode.Reliable: it is sent once and the rule says nothing. If every bit matters, set the rule to none in .editorconfig or around the field (#pragma warning disable ME110). Fields of [Predicted] components are left out: both sides must compute with the same value.");

        public static ImmutableArray<DiagnosticDescriptor> All { get; } = ImmutableArray.Create(
            NotPartial, NestedOrGeneric, BadComponentField, BadMessageParameter, NoPrimaryConstructor, BadQuantize, SyncOnEvent,
            HandlerSignature, HandlerDirection, SendDirection, HandlerOutsideSystem, SystemConstructor, TooEarly, StateInSystem,
            SyncOutsideComponent, AsyncInSystem, UnquantizedSync);
    }
}

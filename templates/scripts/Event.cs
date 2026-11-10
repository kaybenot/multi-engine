using System.Numerics;
using MultiEngine;

namespace {{NAMESPACE}};

/// <summary>
/// Event = "something happened" in one world (the server, or one client), for anyone there who
/// cares: other systems, UI. Not sent over the network (that is what RPCs are for) and not stored
/// on entities. Unmanaged data only, like a component (FixedString64 for short text).
///
///   Emit:     Events.Emit(new {{NAME}} { Entity = e, Amount = 5 });
///   Handle:   [Handler] void On{{NAME}}(in {{NAME}} e) { ... }       (in any system of that side)
///   Or read:  foreach (ref readonly var e in Events.Read<{{NAME}}>()) { ... }
///
/// Window > Analysis > Events shows them live in play mode.
/// </summary>
[Event]
public partial struct {{NAME}} : IEvent
{
    public EntityId Entity;
    public int Amount;
}

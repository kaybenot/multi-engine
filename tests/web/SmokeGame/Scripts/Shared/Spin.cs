using MultiEngine;
namespace WebSmoke;
/// <summary>Turned by the server, replicated to the client.</summary>
[Component]
public partial struct Spin { [Sync] public float Angle; }
/// <summary>The player wants to see the other map.</summary>
[ServerRpc] public partial record Travel(EntityId Traveller);

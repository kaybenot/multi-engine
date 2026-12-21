using MultiEngine;
namespace WebSmoke;
/// <summary>Turned by the server, replicated to the client.</summary>
[Component]
public partial struct Spin { [Sync] public float Angle; }

using MultiEngine;

namespace {{NAMESPACE}};

// Messages: the serialization code is generated. Handle them with [Handler] methods.
// [ServerRpc] = client -> server, [ClientRpc] = server -> clients (Reliable = false for cosmetic spam).
[ServerRpc]
public partial record {{NAME}}(EntityId Target, int Value);

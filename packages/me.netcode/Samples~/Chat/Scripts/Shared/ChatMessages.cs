using MultiEngine;

namespace Samples.Chat;

// The messages of the Chat sample (package me.netcode). A [ServerRpc] goes from a client to the
// server, a [ClientRpc] from the server to clients; the source generator writes their
// serialization, so a message is just a partial record of plain data.

/// <summary>A client asks to say something.</summary>
[ServerRpc] public partial record SayRequest(FixedString64 Text);

/// <summary>The server tells clients who said what.</summary>
[ClientRpc] public partial record ChatLine(Player From, FixedString64 Text);

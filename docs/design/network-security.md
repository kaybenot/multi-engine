# Network security: limits, encryption, lag compensation, NAT traversal

Status: **stage 1 implemented** (limits against abusive clients, the ENet slot fix). Stages 2–4 are planned below.
Concerns: `me.netcode` (`ServerHost`, settings), `me.net.enet`, the editor's Project Settings → Network, `runtime/server`,
`runtime/client`.

## 1. Starting state (checked in the code, v0.5.0)

| Area | How it was | Problem |
|---|---|---|
| Handshake | Hello within `helloTimeout`, credential verified within `authTimeout`, at most `maxPendingConnections` connections in the handshake, a credential at most 16 KiB | good; nothing after the handshake |
| RPCs | `RpcRegistry` checks the id and the direction; a payload up to 64 KiB | no rate limit: one client can make the server run a handler thousands of times a second |
| Malformed messages | `BitReader` stops at the first bad read, the rest of the message is ignored, a warning is logged | no consequence: a client can send garbage forever and fill the log |
| Input stream | its own rate limits and validators (`docs/design/realtime-interactions.md`, stage 8) | only for the input stream |
| Bytes | none | a client can make the server read and parse as much as its uplink carries |
| ENet | `enet_host_create` defaults: 32 MB per message, 32 MB of unread data per peer, every slot from one address | one peer can make the server allocate 32 MB per message and take every slot |
| Refused clients | `ServerHost::reject` calls `transport.disconnect` and waits for a `Disconnected` event to clean up | ENet reports none for a connection the server closed itself: a refused or kicked client kept its `Connection` forever and counted toward `maxClients`. `JoinedTransport` (host co-op) had a workaround; the dedicated server had none |
| Encryption | none: ENet sends plain UDP | anyone on the path reads chat, RPCs and the credential in Hello (short-lived and one-time, see `me.auth`, but readable) and can inject packets into an existing connection |
| Lag compensation | `StateHistory`: capsules in the past (`History.Overlap`, `History.Sweep`) on two time axes, `NetView.ViewTimeOf` for the time a player saw; `me.interactions` and `me.projectiles` judge hits with them | only entities in high-fidelity groups are recorded; no hitscan helper that picks the time per target and stops at walls |
| NAT | host co-op (`Session.OpenToNetwork`) listens on a UDP port | friends need a LAN, port forwarding or a VPN |

## 2. Decisions

1. **Limits live in `ServerHost`, not in the transport.** The server knows what a message is (an RPC, an input, a malformed
   record), so it can count each kind; the transport only knows bytes. The transport adds what only it can do (ENet's message
   size, waiting data, connections per address).
2. **Over the limit is dropped, a pattern of abuse is a kick.** A single dropped RPC must not end a player's game (a lag spike
   can deliver a burst), so every offence adds *strike points* that fade with time; at `maxStrikes` the player is removed with
   the Reject code `protocol`. Points: malformed message, unknown message type or RPC 5; a dropped RPC 1; a dropped reliable
   message 2, unreliable 0.5. They fade at 1 point a second. 20 points: four malformed messages in a few seconds, or a
   sustained flood. A corrupted packet now and then never adds up.
3. **The player of a local game is trusted.** `ServerHost::setTrustedConnections`: `LocalServer` trusts its in-memory player,
   not friends over ENet. Play mode in the editor is limited like a dedicated server, so developers see a game that calls too
   many RPCs before players do (a warning in the log, once per player).
4. **Every server-closed connection gets a `Disconnected` event**, from every transport (the in-memory network already did).
   `ServerHost` keeps one cleanup path.
5. **Encryption in the transport, not in `ServerHost`** (stage 2): the server and the client see plaintext messages; a
   connection appears to the server only once the key exchange is done.

## 3. Stage 1: limits against abusive clients (implemented)

`ServerSettings::limits` (Project Settings → Network → **Security**, `Network.json` `"security"`):

| Setting | Default | What |
|---|---|---|
| `rpcsPerSecond`, `rpcBurst` | 60, 120 | RPCs to the server per player (token bucket); more are dropped |
| `bytesPerSecond`, `bytesBurst` | 256 KiB/s, 1 MiB (project: `kilobytesPerSecond`; the burst is four seconds' worth, at least 64 KiB) | everything a connection sends; more is dropped |
| `maxStrikes`, `strikeDecay` | 20, 1/s | strike points before the kick (0: never) |
| `maxConnectionsPerAddress` (`EnetServerSettings`) | 16 | ENet's `duplicatePeers`: players behind one router share an address |
| `maxMessageBytes`, `maxWaitingBytes` (`EnetServerSettings`) | 512 KiB, 4 MiB | ENet's `maximumPacketSize` and `maximumWaitingData` (defaults 32 MB each) |

Also:

- Before Welcome a message may be at most a credential plus 4 KiB; a bigger one is refused at once.
- An unreliable message without its Epoch record, a message without End, a truncated record, an unknown message type and an
  unknown RPC (or one meant for clients) are malformed.
- `ServerHost::abuseStats(client)`: malformed messages, dropped RPCs and messages, current strike points.
- The dedicated server sizes ENet's peers as `maxClients + maxPendingConnections` (at most 4095); before, ENet took 512
  peers whatever the project's maximum.
- ENet's server transport now reports `Disconnected` for a connection the server closed; `JoinedTransport` skips the
  second report.

Tests (`tests/engine_tests.cpp`): "limits against abusive clients" (an RPC flood is dropped and kicked while a calm player
keeps playing, malformed messages from a raw connection, an oversized pre-handshake message, a trusted connection is not
limited, the kicked player's place is free) and "a refused client frees its slot (ENet)" (fails without the transport fix).

## 4. Stage 2: encrypted connections (planned)

- **Where:** `me.net.enet`, around ENet's packets. After ENet connects, the client sends its ephemeral X25519 public key;
  the server answers with its own, both derive two keys (one per direction) with BLAKE2b over the shared secret and the
  transcript. Every packet after that is sealed with XChaCha20-Poly1305 (an 8-byte counter as the explicit nonce, a 16-byte
  tag: 24 bytes per packet); unreliable packets have a replay window, reliable ones are ordered by ENet. The `Connected`
  event comes after the key exchange, so `ServerHost` is unchanged.
- **Server identity:** without it encryption only stops eavesdropping, not a man in the middle. The server gets a long-term
  Ed25519 key (a file next to the server, created on the first start) and signs its handshake answer; the client checks it
  against a key it was given (`client.json` `"serverKey"`, `Session.Connect(address, key)`, a matchmaker's answer). No key
  given: trust on first use is not used (a game client has nowhere sensible to keep it); the connection is encrypted and the
  log says the server is not verified.
- **Library:** Monocypher (one C file, CC0 / BSD-2-Clause, X25519, EdDSA, XChaCha20-Poly1305, BLAKE2b), fetched like the
  other dependencies.
- **Settings:** Network → Security → `encryption`: required (default for new projects) or off (old clients, debugging with
  Wireshark). A mismatch is refused with a clear reason. The in-memory network never encrypts.

## 5. Stage 3: lag compensation for hits (planned)

What exists covers melee and projectiles in high-fidelity groups. Missing for shooters:

- **Recording without groups:** entities with `HistoryShape` and a `LagCompensated` flag are always recorded (every player's
  character in a shooter), not only while they are in a group.
- **A hitscan helper:** `History.Raycast(shooter, origin, direction, maxDistance, out hit)`: for every candidate it rewinds to
  the time the shooter saw it (`NetView.ViewTimeOf` in a group, else the client's interpolation delay plus its input lag),
  stops at the static world (a physics raycast through a hook `me.physics` registers, because `me.netcode` must not depend on
  physics), and limits the rewind (`maxRewindMs`, 250 ms by default) so a very high ping does not shoot around corners.
- The Interaction Debugger shows the rewound capsules of a shot.

## 6. Stage 4: NAT traversal for host co-op (planned)

1. **Port mapping** (no service needed): NAT-PMP / PCP, then UPnP IGD, asked by the host when it opens the game to friends;
   the mapping is removed when it closes. Covers most home routers.
2. **Hole punching** for the rest: the host and the guest learn their public address from a STUN server and exchange them
   through a rendezvous (an endpoint of `templates/services/AccountService`, or the game's own lobby: Steam, Epic), then both
   send to each other at once.
3. A relay (TURN-like) for symmetric NATs is out of scope here; games on Steam get it from a Steam Networking transport
   package.

## 7. Progress

- Stage 1: done (this note's first pull request).

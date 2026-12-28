# Network security: limits, encryption, lag compensation, NAT traversal

Status: **implemented**: limits against abusive clients and the ENet slot fix (stage 1), encrypted connections (2), lag compensation for hitscan (3), router port mapping, UDP hole punching through a rendezvous service, a relay for host co-op and IPv6 (4). What is still open: section 6.5.
Concerns: `me.netcode` (`ServerHost`, settings), `me.net.enet`, the editor's Project Settings → Network, `runtime/server`,
`runtime/client`, `runtime/rendezvous`.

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
| `maxConnectionsPerAddress` (`EnetServerSettings`) | 16 | players behind one router share an address (IPv6: one /64 network) |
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

## 4. Stage 2: encrypted connections (implemented)

- **Where:** around the transport's packets (`me/net/SecureChannel.h`, in `me.netcode` since the WebSocket transport of
  [web builds](web-builds.md) uses it too; it knows nothing about ENet and is tested on
  its own). After ENet connects, the client sends a ClientHello (`0xE1`, its ephemeral X25519 key, 32 random bytes); the
  server answers with a ServerHello (`0xE2`, its ephemeral key, random bytes, its identity key and an EdDSA signature over
  both hellos). Both derive two keys (one per direction) with BLAKE2b keyed by the X25519 secret over both hellos. Every
  packet after that is `0xE3`, a 64-bit counter and a Poly1305 tag (25 bytes), sealed with XChaCha20-Poly1305; the nonce is
  the counter and the channel, the channel is also authenticated. The reliable channel must deliver counters in order;
  the unreliable one has a 256-packet replay window. First bytes `0xE1..0xE3` never start an engine message (message types
  are below `0x40`), so a mismatch is detected from the first packet.
- **`ServerHost` is unchanged:** the transport reports `Connected` only after the key exchange (a connection that has not
  finished it in 5 s is dropped), and only plaintext messages reach the server.
- **Server identity:** the dedicated server keeps the seed of its EdDSA key in `server.key` (created on the first start,
  readable by its user only where the system allows; `--server-key FILE`), writes the public key to `server.pub` and logs it.
  A client given the key (`client.json` `"serverKey"`, `--connect host:port#KEY`, `Session.Connect("host:port#KEY")`)
  refuses any server that cannot sign with it. Without a key the connection is encrypted but not verified (logged). Trust on
  first use was not done: a game client has nowhere sensible to keep keys per server, and a matchmaker can hand out keys
  with addresses. The game build keeps `server.key`/`server.pub` when it rebuilds the server folder. Host co-op uses a new
  key every time.
- **Library:** Monocypher 4.0.3 (one C file, CC0 / BSD-2-Clause), fetched like the other dependencies, compiled into
  me.netcode (first me.net.enet). Random numbers: `BCryptGenRandom` (Windows), `getrandom` (Linux), `arc4random_buf` (macOS).
- **Settings:** Network → Security → Encrypt connections (on by default; old projects get it too, since server and client
  read the same project). A mismatch is refused with a reason the client shows (`ClientHost::closeReason`): ENet's disconnect
  data carries a code, the client transport turns it into text in the `Disconnected` event (`NetEvent::data`). The
  in-memory network never encrypts.
- **Not covered:** ENet's own headers (acknowledgements, pings, disconnects) are not authenticated, so an attacker on the
  path can still end a connection (as with any UDP game); it cannot read or inject game data.

Tests: "secure channel (key exchange, sealed packets, replays)" (pinned and unpinned handshakes, a wrong key, a changed
ServerHello, another version, tampered, replayed, skipped, reordered and too old packets) and "encrypted connections over
ENet" (verified, unverified, a wrong key, plaintext to an encrypting server, encryption to a plain server, both off). The
existing "gameplay over UDP (ENet)" test now runs encrypted.

## 5. Stage 3: lag compensation for hitscan (implemented)

What existed covered melee and projectiles in high-fidelity groups (`me.interactions`, `me.projectiles`: judged on the
history, as the player saw it). Added for shooters:

- **Recording without groups:** every entity with a `HistoryShape` is recorded each tick, in a group or not (before, only
  group members and a second after they left). A game without `HistoryShape` and `NetFidelity` still pays nothing.
- **`MapInstance::raycastPast(PastRay, PastHit&)`** (C#: `History.Raycast`): every entity with history is rewound to the
  time the shooter showed it (`pastTimeFor`): a group member by the delay the shooter reported for its group
  (`viewOffset`, clamped to its tier already); any other by the shot's `viewTime`, which the client takes from
  `NetView.ViewTimeOf` (its interpolation time) and sends with the shot. The server clamps: the shot's time to
  `[now - maxInputAge, now]`, the rewind to `min(maxRewindMs, the Engaged view offset its lag allows + the interpolation
  delay)`. Ray against each capsule at its time (analytic ray-capsule; a thick shot adds its radius).
- **Walls:** the physics world as it is now (`PhysicsWorld::raycast` on the instance; no new hook was needed, the interface
  is in the core) stops the shot; bodies of entities with history are passed through, their past capsule counts instead.
  `worldLayers` picks the layers (0: nothing stops it).
- **Setting:** Network → Security → Max rewind (250 ms). `ServerSettings::lagCompensation.interpolationDelay` comes from the
  project's interpolation delay (local games: their own).

Not done: the Interaction Debugger does not draw past shots yet; a game that wants it can add a history event
(`History.AddEvent`).

Test (`tests/realtime`, "testHitscanLagCompensation"): a client with a 100 ms ping shoots at a target moving 10 m/s where
its screen showed it (2.5 m behind the target's place on the server when the shot arrives): hit, rewound to the
client's view time; the same ray at the target's current place misses; a view time claimed a second back is clamped to
250 ms; a wall added in between stops the shot (and `worldLayers = 0` passes it); a shot from the future is moved to now.

## 6. Stage 4: NAT traversal for host co-op

### 6.1 Port mapping (implemented)

- `me/net/PortMapping.h` (me.net.enet): on a worker thread, NAT-PMP (RFC 6886, to the default gateway on UDP 5351; PCP
  routers answer it too) and, if that fails, UPnP IGD (SSDP search, the device description, `WANIPConnection:2/1` or
  `WANPPPConnection:1`, SOAP `AddPortMapping` and `GetExternalIPAddress`). The mapping lives two hours, is renewed at half
  its life and removed (`DeletePortMapping`, or a NAT-PMP request with lifetime 0) when the object is destroyed.
- `withPortMapping(transport, options)` wraps the server transport of host co-op (`runtime/client` `listenRemote`); the
  mapping goes when the game closes to the network. The result is logged: the external address and port to give friends,
  or both methods' reasons.
- Setting: Network → Local game → Forward the port on the router (`Network.json` `local.mapPort`, on by default).
- The default gateway comes from `GetIpForwardTable` (Windows) and `/proc/net/route` (Linux); on macOS only UPnP is tried.
- The SSDP search goes out on every network interface, each from its own socket. Left to itself the system sends multicast
  to one of them: on a PC with Radmin VPN that was the VPN, and the router was never asked. Other devices answer the search
  too (a second router used as an access point): the default gateway's answer is tried first, the others follow for at most
  a second after the first answer.
- Test: "port mapping (NAT-PMP, UPnP) for host co-op": packet and XML parsing, then the whole UPnP exchange against a
  pretend router (the engine's `HttpServer`) after NAT-PMP gets no answer, the removal on destruction, and the error text
  when neither works.

### 6.2 Hole punching, rendezvous and relay (implemented)

**Decision: one small UDP service of the engine's own** (`me/net/Rendezvous.h`, the program `MultiEngineRendezvous`)
instead of a public STUN server plus a rendezvous endpoint in `templates/services/AccountService`:

- The rendezvous must see the router mapping of the *game's* UDP socket. AccountService speaks HTTP over TCP, so it sees
  another mapping; a STUN answer would have to be carried there by the game. A UDP service that the game's socket talks to
  sees the mapping itself: it is the STUN server and the rendezvous at once.
- The relay must be UDP too, and it needs the same state (which host, which guest). One process, one port to document.
- Public STUN servers belong to someone else (rate limits, privacy: they see every player); a game's own service is one
  more small program its developer already runs next to the dedicated server or the account service.
- Platforms with a network of their own (Steam) listen beside UDP: an `ITransportProvider` gives them a transport and an address scheme ([Steam and Discord](steam-and-discord.md)).

**Protocol** (`Rendezvous.h`, version 2; the service and the games must have the same version): fixed 164-byte datagrams
starting with `FF FF 'M' 'R'`, which an ENet packet never starts with (peer id 0xFFF with session bits and the compressed
flag), so the protocol shares the game's socket with ENet: ENet's `intercept` callback takes them out before ENet parses
anything. Every answer has the size of its request (no amplification). Everything is sent to the service's IPv4 and its
IPv6 address when its name has both (6.3).

1. **Register.** A host opened to the network (`EnetServerSettings::rendezvous`) sends `Register` every 10 s (1 s until
   the first answer) with a random 16-byte token it picked, its own addresses and the port its router forwards. The service
   answers with a 6-character code (no 0/O, 1/I/L) and the host's public address as it saw it. The token is the game: a
   repeated `Register` (a lost answer, the other IP version) gets the same code, only its holder can refresh or close the
   code, and the host keeps its code across a restart of the service. The refresh also keeps the router's mapping open.
   `Unregister` when the game closes; 45 s without a refresh forgets it.
2. **Join.** A guest (`joinEnet`) sends `Join(code, nonce, its own addresses)`, every 0.5 s until it found a path (any of the
   packets may be lost). The service answers `JoinInfo` (the host's addresses, its public identity key, whether the relay
   is available) and sends `Introduce` (the guest's addresses) to the host.
3. **Punch.** Both sides send `Punch(nonce)` to every address of the other every 100 ms; each `Punch` with a known nonce is
   answered with `PunchAck`. The guest also punches toward an address it got a `Punch` from (a host behind a symmetric NAT
   has another port on this path than the service saw). The guest connects ENet to the first address a `PunchAck` comes
   from (a path that works in both directions; the LAN address wins on one network). 2.5 s without one: the relay.
4. **Relay.** `RelayRequest(code, nonce)`: the service opens a UDP port for this guest and sends `RelayOffer(port, token)`
   to both. Both send `RelayBind(token, role)` to that port (from their game socket, so a symmetric NAT's new mapping is
   learned there); the relay answers `RelayBound` and from then on forwards every datagram from the host's bound address
   to the guest's and back. The guest connects ENet to `service:port`; the host sees the guest at that address. ENet and
   the encryption run end to end through it, the relay only copies bytes. The two sides may use different IP versions. A
   direct ENet connection that times out before the handshake also falls back to the relay.
5. **The host's key.** `Register` carries the host's public identity key and `JoinInfo` passes it on; a guest without a
   key of its own pins it, so someone on the path between host and guest cannot pose as the host (the service has to be
   trusted for that, which it is anyway: it hands out the addresses).

**Limits of the service:** 4096 games, 8 per public IP address (IPv6: per /64); 256 relays, 16 per game; 512 KiB/s each direction of a
relay (more is dropped); 10 requests a second per IP address (a wrong code costs 3, so guessing codes is slow: 31^6 ≈ 900
million codes); a relay port closes after 30 s without traffic, every relay of a game closes with the game.

**In the engine:**

- Settings: Network → Local game → Rendezvous service (`local.rendezvous`, `host[:port]`, default port 7790) and Relay when
  there is no direct path (`local.relay`). `runtime/client` passes them to `listenEnet` for host co-op and answers
  `Session.Connect("code:K7QM2X")` with `joinEnet`.
- `ITransport::reach(TransportReach&)`: a server transport says how the internet reaches it (public address, join code).
  `JoinedTransport` and the port-mapping wrapper pass it on (a forwarded port's address wins: friends can connect to it
  directly); `ISessionControl::networkReach` → native API v26 `sessionNetworkReach` → C# `Session.PublicAddress`,
  `Session.JoinCode`, and `Session.ConnectWithCode(code)`.
- `MultiEngineRendezvous [--port 7790] [--bind ADDRESS] [--relay-ports 40000-40999] [--no-relay] [--max-games N]
  [--max-relays N] [--relay-kbps N]`: built with the server (`build.sh server`), installed in the SDK's `bin/`.
- The server transport counts connections per IP address (`maxConnectionsPerAddress`, 16): every relayed guest of a host comes from the
  service's address, so host co-op switches that limit off (Max friends is the limit there). The service relays at most 32 friends of
  one game by default, as many as Max friends; it is an option of the service.
- Test: "rendezvous, hole punching and relay for host co-op" (`tests/engine_tests.cpp`): the protocol's encoding, a host
  that registers and gets its code, a guest that joins over a punched direct path (encrypted, the key from the service),
  one that comes through the relay (`punch = false`: on one machine every path is direct), a wrong code, a guest that
  pins another key (refused), and the code and relays gone when the host closes. The host co-op test checks
  `GameSession::networkReach`.

### 6.3 IPv6 (implemented)

**Decision: [ENet6](https://github.com/SirLynix/enet6) instead of ENet.** ENet 1.3 stores an address in 32 bits. The
approaches considered: patching ENet ourselves (about ten places in its core and both socket files, to maintain forever);
keeping ENet and hiding IPv6 addresses behind 32-bit handles in our own socket file (a table an attacker can fill); and
ENet6, a maintained fork (MIT) that keeps ENet's protocol on the wire. ENet6's limit of connections per address compares ports too and so limits nothing: the
server transport counts them itself.

- **One dual-stack socket** per host and client (IPv6 with `IPV6_V6ONLY` off; IPv4 peers appear as `::ffff:a.b.c.d`), so the
  router's IPv4 mapping the service saw stays the game's. A machine without IPv6 gets an IPv4 socket. `--bind` /
  `server.json` take an IPv4 or IPv6 address; empty, `0.0.0.0`, `::` and `*` mean every interface of both.
- **Connecting to a name** with several addresses (A and AAAA) starts them a quarter of a second apart and keeps the first
  that answers (the idea of RFC 8305), without addresses this machine has no route to. A broken IPv6 path costs 250 ms.
- **Addresses in text:** `[2001:db8::5]:7777` or `2001:db8::5` (`parseHostPort`, `formatHostPort`): `--connect`, `client.json`,
  `Session.Connect`.
- **Rendezvous:** a host is known by its token, so its IPv4 and IPv6 registrations are one game with both addresses. Each
  side also tells its own IPv6 address: IPv6 has no NAT, so that is its public address, and two players with IPv6 meet over
  it even when the service has only IPv4. Punching still matters for IPv6, because home routers have a firewall that lets
  only answers in. A guest with only IPv6 and a host with only IPv4 play through the relay (the service needs both).
- **Limits per address** count an IPv6 /64 network as one address (`addressGroup`): a home gets at least that much, so
  single addresses cost an attacker nothing. This holds for connections, games per address and request rates.
- **Not covered:** port mapping is IPv4 only, so joining a host by its IPv6 *address* needs the port opened in the router's
  IPv6 firewall by hand (the join code does not); link-local addresses (`fe80::`); the WebSocket server, the admin channel
  and the remote profiler listen on IPv4.

### 6.4 Tried through simulated routers

`tests/nat/nat_lab.py` (Linux, root) builds a small internet from network namespaces for each scenario: the service, a
router with NAT and a firewall before the host, another before the guest. It runs `MultiEngineRendezvous --test-host` and
`--test-join` on both sides, which use the transport of a game, and compares the path with what those routers allow:

| Host's router | Guest's router | Path |
|---|---|---|
| usual (port kept, only answers let in) | usual | direct |
| symmetric NAT (another port per destination) | usual | relay |
| usual | symmetric | relay |
| symmetric | symmetric | relay |
| port forwarded by hand | symmetric | direct |
| symmetric, forwards the port on request (NAT-PMP) | usual | direct (found by this test: it took the relay) |
| symmetric, forwards the port on request (UPnP); the host has a VPN, another device answers the search first | usual | direct |
| symmetric | full cone | direct (found by this test: it took the relay) |
| the same router | the same router | direct, over the LAN |
| symmetric, both players with IPv6 | symmetric | direct over IPv6, also with a service that has only IPv4 |
| IPv4 and IPv6, or IPv6 only | IPv6 only | direct over IPv6 |
| IPv4 only | IPv6 only | relay |
| IPv6 that loses everything | usual | direct over IPv4 |
| usual, 3 % loss in each router and direction | usual | direct |
| usual, 0.7 s round trip | usual | direct |

Fixed on the way: the two rows above; a guest never told its LAN address (its socket had no port yet when it asked); a lost
answer to the first `Register` left a second game on the service (counted against the limit per address) until it timed
out; a lost `Introduce` made the guest take the relay.

**ENet's packet throttle is off** (`sendEverything` in `EnetTransport.cpp`). ENet drops unreliable packets on purpose while
round trips are longer than usual. Round trips of a game vary with the frames of both programs, so on a connection that lost
nothing it dropped up to 20 % of them (in a test with uneven frames, 145 of 678 one way). Snapshots have a budget per client
and tick already. Test: "unreliable messages are all sent (ENet)".

### 6.5 Open

1. **Real routers.** One home network was tried from the inside (Windows 11, a router with NAT-PMP and UPnP off, Radmin VPN):
   its NAT keeps the port for every destination, so hole punching should work there; it does not send packets for its own
   public address back in (no hairpin), so players behind it need the LAN address, which the service passes on. It also
   showed the two problems of the search in 6.1 and ENet's packet throttle (below). Still to try: two networks. The simulated ones follow Linux's NAT; real ones have their own habits. To try it with a friend over the
   internet, run the service on a public machine and `MultiEngineRendezvous --test-host` / `--test-join` on both sides (see
   the package's documentation): no game is needed, and both sides print the path and its quality.
2. **Port prediction** for symmetric NAT on one side only (guessing the next port) is not attempted: those guests use the
   relay.
3. **Steam:** in since engine 0.11: games on Steam get punching and relays from Steam's network ([Steam and Discord](steam-and-discord.md)). Real connections through it are still to be tried.

## 7. Progress

- Stage 1: done.
- Stage 2: done.
- Stage 3: done.
- Stage 4: done: port mapping (6.1), hole punching, rendezvous, relay and the address in the C# API (6.2), IPv6 (6.3), simulated routers (6.4); open: 6.5.

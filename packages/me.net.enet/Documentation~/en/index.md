# UDP transport (ENet)

How a game server and its clients talk over the internet: UDP with [ENet](http://enet.bespin.org/) (its fork [ENet6](https://github.com/SirLynix/enet6), for IPv6), which gives each connection a reliable ordered channel (messages, rare component changes) and an unreliable one (positions every tick, where a late packet is worthless anyway). [Netcode](package:me.netcode) decides *what* to send; this package only moves the bytes.

It is used by game builds - the editor's Play mode connects its server and clients in memory instead, with simulated lag and loss. Game code never sees the transport: the same scripts run in both.

## Usage example

Build the game (File → Build Settings..., Ctrl+Shift+B), then start a dedicated server and connect clients to it:

```text
MyGameServer.exe --port 7777
MyGame.exe --connect 127.0.0.1:7777
MyGame.exe --connect 127.0.0.1:7777 --user-data Saved/Player2   (a second client on the same machine)
```

| Option | Where | Meaning |
|---|---|---|
| `--port 7777` | server | UDP port (default: Project Settings → Network → UDP port) |
| `--bind 127.0.0.1` | server | listen only on this IPv4 or IPv6 address (default: all, IPv4 and IPv6) |
| `--connect host[:port]` | client | the server; clients reconnect by themselves if it is not up yet |
| `--connect host:port#KEY` | client | also check the server's key (below) |
| `--server-key FILE` | server | where the server keeps its key (default: `server.key` next to it) |

Open the UDP port in the firewall of the server machine. A Linux server is built from the same window (platform Linux, through WSL; the .NET 11 runtime must be installed on the server).

## IPv6

Servers and local games opened to friends take IPv4 and IPv6 players on the same port; a machine without IPv6 uses IPv4 alone. An IPv6 address with a port is written in brackets: `--connect [2001:db8::5]:7777`, the same in `client.json` and `Session.Connect`. When a server's name has both kinds of address (A and AAAA records), the client tries one after another, a quarter of a second apart, and stays with the first that answers.

Home routers forward IPv4 ports when the game asks, but not IPv6: a friend who joins by the host's IPv6 *address* needs the port opened in the router's IPv6 firewall. Joining with a code (below) needs nothing. The limit of connections per address takes an IPv6 /64 network (what one home gets) as one address. WebSocket connections of browsers are IPv4 only; a TLS proxy in front of the server takes both.

## Encryption and the server's key

Connections are encrypted (Project Settings → Network → Security → Encrypt connections; server and clients must agree). Each connection starts with a key exchange (X25519), every packet is then encrypted and signed (XChaCha20-Poly1305, 25 bytes more per packet), and replayed or changed packets are dropped.

Encryption alone stops eavesdropping, but a client also has to know it talks to **your** server and not to someone in between. On its first start the dedicated server creates its key, `server.key` (keep it secret and keep it: a new key means clients need the new public key), and writes the public half to `server.pub`. Give that to clients:

```json
{"server": "play.example.com:7777", "serverKey": "3f9a...64 hex digits...c210"}
```

in `client.json` next to the game, or `Session.Connect("play.example.com:7777#3f9a...c210")` from game code (a server browser or matchmaker that hands out addresses can hand out keys the same way). A client with a key refuses any server that cannot prove it holds the matching `server.key`. Without a key the connection is still encrypted, but not verified; the client's log says so. A game build keeps `server.key` and `server.pub` when it rebuilds the server folder.

A local game opened to friends (co-op with a host) encrypts too, with a new key every time, so friends cannot verify the host.

## Co-op over the internet: the rendezvous service

A player who opens a local game to friends ([co-op with a host](single-and-multiplayer.md#co-op-with-a-host)) gets a join code when the project names a rendezvous service (Project Settings → Network → Local game → Rendezvous service). The service introduces the host to each friend who joins with the code, so both can punch a path through their routers, and relays the game for friends when no direct path works. It is the program `MultiEngineRendezvous` (in the engine's `bin/`, built with the server: `build.sh server`), one small process for all of a studio's games:

```text
MultiEngineRendezvous --port 7790 --relay-ports 40000-40999
```

| Option | Meaning |
|---|---|
| `--port 7790` | the UDP port games talk to (the default; the setting's `host` without a port means 7790) |
| `--bind ADDRESS` | listen only on this IPv4 or IPv6 address (default: all, IPv4 and IPv6) |
| `--relay-ports FIRST-LAST` | one port of this range per relayed friend (default: any free port); open them in the firewall too |
| `--no-relay` | introductions only: friends whose routers block a direct path cannot join |
| `--max-games N`, `--max-relays N` | games and relayed friends at once (4096 and 1024; 0: no limit) |
| `--max-games-per-address N`, `--max-relays-per-game N` | 8 and 32 (0: no limit) |
| `--requests-per-second N` | requests of one address (10; 0: no limit) |
| `--relay-kbps N` | bandwidth of each direction of one relay, KiB/s (512); more is dropped |

Run it on a machine with a public IPv4 address, best with IPv6 too (name it with an A and an AAAA record), and open UDP 7790 (and the relay ports). With both, a friend who has only IPv6 can play with a host who has only IPv4, through the relay. The service and the games must come from engine versions with the same rendezvous protocol: update the service together with the game. It keeps nothing on disk. Relayed packets stay encrypted end to end: the service sees only their size. Limits against abuse (options above): 8 games per public address (IPv6: per /64 network), 32 relays per game, 10 requests a second per address (wrong codes cost more, so codes cannot be guessed quickly). How it works: the design note `docs/design/network-security.md`, section 6.2.

### Trying a connection without a game

The same program checks whether two players' routers let them connect. It uses the transport of a real game, so what works here works in the game:

```text
MultiEngineRendezvous --test-host play.example.com            (the host: prints a code)
MultiEngineRendezvous --test-join play.example.com K7QM2X     (the friend)
```

The friend's side says which path it found (`connecting to 203.0.113.5:7777 directly`, or `through the relay`), measures for ten seconds and prints the round trip and the lost messages. `--test-host` takes `--port N` (default 7777) and `--no-port-mapping` (do not ask the router to forward the port), `--test-join` takes `--seconds N` and `--relay-only`.

In C++: `EnetServerSettings::rendezvous` / `relay` for the host, `joinEnet(EnetJoinSettings{rendezvous, code}, settings)` for a guest, `rendezvous::Server` (`me/net/Rendezvous.h`) for the service itself.

## In C++: another transport

The transport is an interface, `me::ITransport` (`me/net/Transport.h`, package me.netcode): `send` on a channel (reliable or unreliable), `poll` events (connected, data, disconnected), `disconnect`. A package can implement it (WebSockets, Steam networking, a relay) and replace ENet without touching the rest of the netcode; the in-memory `LoopbackNetwork` (`me/net/LoopbackTransport.h`) is the smallest example.

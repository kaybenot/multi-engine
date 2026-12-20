# UDP transport (ENet)

How a game server and its clients talk over the internet: UDP with [ENet](http://enet.bespin.org/), which gives each connection a reliable ordered channel (messages, rare component changes) and an unreliable one (positions every tick, where a late packet is worthless anyway). [Netcode](package:me.netcode) decides *what* to send; this package only moves the bytes.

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
| `--bind 127.0.0.1` | server | listen only on this address (default: all) |
| `--connect host[:port]` | client | the server; clients reconnect by themselves if it is not up yet |

| `--connect host:port#KEY` | client | also check the server's key (below) |
| `--server-key FILE` | server | where the server keeps its key (default: `server.key` next to it) |

Open the UDP port in the firewall of the server machine. A Linux server is built from the same window (platform Linux, through WSL; the .NET 8 runtime must be installed on the server).

## Encryption and the server's key

Connections are encrypted (Project Settings → Network → Security → Encrypt connections; server and clients must agree). Each connection starts with a key exchange (X25519), every packet is then encrypted and signed (XChaCha20-Poly1305, 25 bytes more per packet), and replayed or changed packets are dropped.

Encryption alone stops eavesdropping, but a client also has to know it talks to **your** server and not to someone in between. On its first start the dedicated server creates its key, `server.key` (keep it secret and keep it: a new key means clients need the new public key), and writes the public half to `server.pub`. Give that to clients:

```json
{"server": "play.example.com:7777", "serverKey": "3f9a...64 hex digits...c210"}
```

in `client.json` next to the game, or `Session.Connect("play.example.com:7777#3f9a...c210")` from game code (a server browser or matchmaker that hands out addresses can hand out keys the same way). A client with a key refuses any server that cannot prove it holds the matching `server.key`. Without a key the connection is still encrypted, but not verified; the client's log says so. A game build keeps `server.key` and `server.pub` when it rebuilds the server folder.

A local game opened to friends (co-op with a host) encrypts too, with a new key every time, so friends cannot verify the host.

## In C++: another transport

The transport is an interface, `me::ITransport` (`me/net/Transport.h`, package me.netcode): `send` on a channel (reliable or unreliable), `poll` events (connected, data, disconnected), `disconnect`. A package can implement it (WebSockets, Steam networking, a relay) and replace ENet without touching the rest of the netcode; the in-memory `LoopbackNetwork` (`me/net/LoopbackTransport.h`) is the smallest example.

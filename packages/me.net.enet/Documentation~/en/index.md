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

Open the UDP port in the firewall of the server machine. A Linux server is built from the same window (platform Linux, through WSL; the .NET 8 runtime must be installed on the server).

## In C++: another transport

The transport is an interface, `me::ITransport` (`me/net/Transport.h`, package me.netcode): `send` on a channel (reliable or unreliable), `poll` events (connected, data, disconnected), `disconnect`. A package can implement it (WebSockets, Steam networking, a relay) and replace ENet without touching the rest of the netcode; the in-memory `LoopbackNetwork` (`me/net/LoopbackTransport.h`) is the smallest example.

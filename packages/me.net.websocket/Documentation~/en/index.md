# WebSocket transport

How a game in a browser plays on a dedicated server. A page cannot send UDP, so the [Web build](package:me.graphics.webgpu) of a multiplayer game connects over WebSocket instead, and the dedicated server listens for both: players over UDP ([ENet](package:me.net.enet)) and players in browsers are in the same game. Game code never sees the difference.

## Usage example

Turn it on in Project Settings → Network → WebSocket (browsers) → Listen for browsers (or start the server with `--websocket-port`), build the server for Windows or Linux and the client for Web:

```text
MyGameServer --port 7777 --websocket-port 7778
```

| Option | Where | Meaning |
|---|---|---|
| `--websocket-port 7778` | server | TCP port for browsers (default: Project Settings → Network → WebSocket port when it is on; 0: off) |
| `server` in `client.json` | web client | `host` or `host:port`: the browser goes to `ws://host:<WebSocket port>/` (`wss://` on a page served over https); or a whole address, `wss://game.example.com/play` |
| `?arg=--connect&arg=wss://...` | page URL | another server for one visit |

The client of a Web build reads `game/client.json` on the web server, so the address can be changed after the build without building again.

## https and wss://

A page served over https may only open `wss://` (WebSocket over TLS). The server itself speaks plain `ws://`: put a TLS proxy in front of its port, for example Caddy:

```text
game.example.com {
    handle /play { reverse_proxy 127.0.0.1:7778 }
    handle { root * /srv/mygame; file_server }
}
```

and set `"server": "wss://game.example.com/play"` in `client.json`. The game's own encryption works through the proxy unchanged: the server's key in `client.json` (`"serverKey"`) is checked end to end, so the proxy cannot read or change the game's traffic either.

## Allowed pages

Project Settings → Network → WebSocket → Allowed pages limits which sites may connect (the browser's `Origin`, such as `https://game.example.com`). Without a list any page can open a connection to the server; the game's sign-in still decides who may play.

## How it works

- One game message is one binary WebSocket message: a channel byte, then the message (sealed with the connection's keys when encryption is on, 25 bytes more, as over UDP).
- TCP delivers both channels in order. When a slow connection has more than 256 KB waiting, unreliable messages to it (snapshots) are dropped, so a browser does not fall further and further behind; past 8 MB the server closes it.
- The server pings every 5 s (round trip in the statistics) and closes a connection that is silent for 30 s, or that has not finished the handshake within 10 s.
- Limits: connections per IP address (Project Settings → Network → Security), the biggest message (512 KB).
- Outside a browser the package has a client too (`--connect ws://host:port/`), used by its tests; it speaks `ws://` only.

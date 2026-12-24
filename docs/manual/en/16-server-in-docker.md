# A game server in Docker

Every engine release comes with a ready image of the dedicated server: `ghcr.io/kaybenot/multi-engine-server`. It holds the Linux server, the engine's libraries and .NET; your game is a folder you give it. So a game built on Windows runs on any Linux machine with Docker, on Intel, AMD and ARM processors alike, without WSL, compilers or .NET installed there.

## Start it

1. **File → Build Settings**, the platform you work on (Windows is fine), **Build**. You need the server folder, `Builds/Windows/MyGameServer`: the one with `game.json`.
2. Copy that folder to the server machine and run:

```sh
docker run -d --name mygame --restart unless-stopped \
  -v /srv/MyGameServer:/game:ro \
  -v mygame-data:/data \
  -p 7777:7777/udp \
  ghcr.io/kaybenot/multi-engine-server:0.7.0
```

Players connect to the machine's address on UDP port 7777 (open it in the firewall, for **UDP**). `docker logs -f mygame` shows the server's log, and `docker stop mygame` ends it the way Ctrl+C does: the database is written first.

**The image's tag is the engine version your game was built with.** The C# in your game and the C++ in the image are two halves of one version, so the server refuses a game of another one and says which tag it needs.

| Folder | What |
|---|---|
| `/game` | the game's server build. The server never writes here, so it can be read-only. |
| `/data` | everything the server writes: `Saved/` (the SQLite database, prefs, saved games), `server.key` and `server.pub` (its identity), `admin.token`, `Crashes/`, `Profiles/`. Keep it in a volume and back it up: without one a new container starts from nothing, with a new key. |

A folder of the host as `/data` must be writable by user 1654, which the server runs as: `chown -R 1654:1654 /srv/mygame-data`.

## Options and ports

Arguments after the image's name go to the server, the same as for `MyGameServer.exe`:

```sh
docker run ... -p 7777:7777/udp -p 7778:7778 ghcr.io/kaybenot/multi-engine-server:0.7.0 --map Arena --websocket-port 7778
```

- **Another port:** the simplest is to change only the outside one, `-p 9000:7777/udp`. If the game itself listens on another port (Project Settings → Network, `server.json`), publish that one: `-p 9000:9000/udp`.
- **`server.json` with `"bind": "127.0.0.1"`** makes the server unreachable from outside its container. Leave `0.0.0.0`.
- **Browsers** ([me.net.websocket](package:me.net.websocket)) need the WebSocket port too, over TCP.
- **The admin channel:** `-e ME_ADMIN_TOKEN=... -p 127.0.0.1:7779:7779` and `--admin-port 7779 --admin-bind 0.0.0.0`. It is plain HTTP: publish it only on `127.0.0.1` or a private network.
- **The console:** with `docker run -it` (or `docker attach` to a container started with `-it`) you can type `status`, `kick 3`, `help`.

## An image of your game

For a hosting service that takes images, put the game into one. This `Dockerfile` goes next to the server folder:

```dockerfile
FROM ghcr.io/kaybenot/multi-engine-server:0.7.0
COPY MyGameServer /game
```

`docker build -t mygame-server .` makes it. If the image is public, delete `server.key` from the folder first: it is the server's secret identity (a build keeps the one from an earlier start). `/data` still needs a volume.

## With PostgreSQL

SQLite in `/data` is enough for one server. With a separate database, both fit in one `compose.yaml`:

```yaml
services:
  game:
    image: ghcr.io/kaybenot/multi-engine-server:0.7.0
    restart: unless-stopped
    depends_on:
      db: { condition: service_healthy }
    ports: ["7777:7777/udp"]
    volumes: ["./MyGameServer:/game:ro", "game-data:/data"]
    environment:
      ME_DB_PROVIDER: postgres
      ME_DB_CONNECTION: Host=db;Database=game;Username=game;Password=${DB_PASSWORD}
  db:
    image: postgres:17
    restart: unless-stopped
    environment: { POSTGRES_USER: game, POSTGRES_DB: game, POSTGRES_PASSWORD: "${DB_PASSWORD}" }
    volumes: ["db-data:/var/lib/postgresql/data"]
    healthcheck: { test: ["CMD", "pg_isready", "-U", "game"], interval: 2s, retries: 30 }
volumes: { game-data: {}, db-data: {} }
```

Put `DB_PASSWORD=...` in a file named `.env` next to it and run `docker compose up -d`. More about databases: [Saving data](data.md).

## Good to know

- **C++ of your own packages** has to be there for Linux as well: a package built only on Windows brings a `.dll` the image cannot use, and the server's log names it at the start. Ship the package with its Linux library in `Plugins/linux-x64` (see [Packages](packages.md)) and put that `lib<package>.so` next to `game.json`. An ARM server needs the library compiled for ARM64 there. The engine's own packages are all in the image, and C# needs nothing.
- **ARM servers** (`linux/arm64`: AWS Graviton, Oracle Ampere, a Raspberry Pi 4 or 5 with a 64-bit system) run the same tag and the same game folder: Docker takes the half of the image that fits the machine. ARM came after engine 0.7.0; `docker buildx imagetools inspect ghcr.io/kaybenot/multi-engine-server:<version>` lists what a version has.
- **Docker Desktop** (Windows, macOS) can pass every player on with one and the same address, and Project Settings → Network limits the connections of one address. It is fine for trying the server out; host it on Linux.
- **A read-only container** (`--read-only`) also needs `--tmpfs /server:exec,uid=1654 --tmpfs /tmp`.
- **An engine built from source:** `cmake --install build/linux-release --prefix dist/engine`, then `scripts/docker/build.sh dist/engine my-server:dev` makes the same image from it. For ARM, `scripts/docker/arm-engine.sh` makes the engine folder on an ARM64 machine.

#!/usr/bin/env bash
# The web smoke test (docs/design/web-builds.md): a small game (SmokeGame/) built for the browser the way the editor's
# Web build does it, then played in headless Chromium. Passes when the server's C# system runs, its component reaches
# the client's C# system, the page shows no error and downloads the second map's files when the player goes there.
#
#   ./build.sh web            (the engine for the browser: build/web/module and the .wgsl shaders; also bin/managed)
#   tests/web/run-smoke.sh    (ME_WEB_BUILD=<dir> for an engine built elsewhere)
#
# First as singleplayer (the server in the page). With ME_NATIVE_BUILD=<a native build's bin folder with GameServer>
# (./build.sh release server: build/linux-release/bin) also as multiplayer: the dedicated server with WebSocket on, the
# page joining it over WebSocket (package me.net.websocket), encrypted, with the server's key pinned in client.json.
#
# With ME_WEB_THREADS=1: the build with threads (./build.sh web-threads), on a page with the headers it needs.
#
# Needs: the .NET 11 SDK (as for the makers of games: no emsdk, no wasm-tools), python3, and Node.js 24+ with Playwright and
# its Chromium (npm i playwright && npx playwright install chromium) for the browser part.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ENGINE="$(cd "$HERE/../.." && pwd)"
GAME="$HERE/SmokeGame"
THREADS="${ME_WEB_THREADS:-}"
WEB="${ME_WEB_BUILD:-$ENGINE/build/web${THREADS:+-threads}}"   # ME_WEB_BUILD: another build folder of ./build.sh web
[ -f "$WEB/module/dotnet.native.wasm" ] || { echo "ERROR: $WEB/module/dotnet.native.wasm not found: ./build.sh web${THREADS:+-threads} first"; exit 1; }
[ -f "$ENGINE/bin/managed/Engine.Managed.dll" ] || { echo "ERROR: bin/managed not built: ./build.sh release (or dotnet build managed/MultiEngine.sln -c Release)"; exit 1; }
NATIVE=""
if [ -n "${ME_NATIVE_BUILD:-}" ]; then
    NATIVE="$(cd "$ME_NATIVE_BUILD" && pwd)"
    [ -x "$NATIVE/GameServer" ] || { echo "ERROR: no GameServer in $NATIVE"; exit 1; }
fi

echo "=== the game's C# ==="
for side in Shared Server Client; do dotnet build "$GAME/Scripts/$side/Game.$side.csproj" -c Release -nologo -v:quiet; done

make_game() {  # side, game type, folder
    python3 "$HERE/make_game.py" "$ENGINE" "$GAME" "$WEB" "$1" "$2" "$3" "$NATIVE"
    if [ "$1" = client ]; then node "$WEB/bin/me_pack_game.js" "$3" --per-map; fi  # content packages, a map's own apart
}

publish() {  # the client folder -> the site (templates/web, as the editor's Web build)
    rm -rf "$GAME/Web" && cp -r "$ENGINE/templates/web" "$GAME/Web"
    env -u EMSDK -u EMSDK_NODE dotnet publish "$GAME/Web/Game.Web.csproj" -c Release -nologo -v:quiet -o "$GAME/Web/out" -p:MeGame="$1" -p:MeEngineWeb="$WEB/module" ${THREADS:+-p:MeThreads=true}
    rm -rf "$2" && cp -r "$GAME/Web/out/wwwroot" "$2"
    # where main.js looks for the build with threads; it has no other here, so the page fails if it does not take it
    if [ -n "$THREADS" ]; then mkdir "$2/threads" && mv "$2/_framework" "$2/threads/_framework"; fi
}

echo "=== singleplayer: the client folder and the site ==="
make_game client singleplayer "$GAME/Build/game"
publish "$GAME/Build/game" "$GAME/Build/site"
echo "=== the site from Engine.Tools serve (the editor's Build And Run) ==="
SERVE_LOG="$GAME/Build/serve.log"
dotnet "$ENGINE/bin/tools/Engine.Tools.dll" serve "$GAME/Build/site/" > "$SERVE_LOG" &
SERVE_PID=$!
for _ in $(seq 1 50); do grep -q http "$SERVE_LOG" && break; sleep 0.2; done
SERVED="$(grep -o 'http://localhost:[0-9]*/' "$SERVE_LOG" | head -1)"
HEADERS="$(curl -sS --noproxy localhost -D - -o "$GAME/Build/served.json" "${SERVED}game/files.json")"
OUTSIDE="$(curl -sS --noproxy localhost -o /dev/null -w '%{http_code}' --path-as-is "${SERVED}..%2fgame/game.json")"
kill $SERVE_PID
cmp "$GAME/Build/served.json" "$GAME/Build/site/game/files.json"
grep -qi "cross-origin-embedder-policy: require-corp" <<< "$HEADERS" || { echo "ERROR: no headers for threads: $HEADERS"; exit 1; }
[ "$OUTSIDE" = 404 ] || { echo "ERROR: a file outside the site: $OUTSIDE"; exit 1; }
echo "=== singleplayer in Chromium ==="
node "$HERE/smoke.cjs" "$GAME/Build/site" ${THREADS:+--threads}

if [ -z "$NATIVE" ]; then
    echo "(ME_NATIVE_BUILD not set: the multiplayer part over WebSocket is skipped)"
    exit 0
fi

echo "=== multiplayer: the dedicated server (UDP 7777, WebSocket 7778) ==="
make_game server multiplayer "$GAME/Build/server"
SERVER_LOG="$GAME/Build/server.log"
# (the engine's C# asks for .NET 11; a machine with only a newer runtime rolls forward)
( cd "$GAME/Build/server" && exec env DOTNET_ROLL_FORWARD=Major ./GameServer --port 7777 --bind 127.0.0.1 --websocket-port 7778 > "$SERVER_LOG" 2>&1 ) &
SERVER_PID=$!
trap 'kill $SERVER_PID 2>/dev/null || true' EXIT
for _ in $(seq 1 60); do
    grep -q "listening for browsers" "$SERVER_LOG" 2>/dev/null && [ -f "$GAME/Build/server/server.pub" ] && break
    kill -0 $SERVER_PID 2>/dev/null || break
    sleep 1
done
grep -q "listening for browsers" "$SERVER_LOG" || { cat "$SERVER_LOG"; echo "ERROR: the server did not start"; exit 1; }

echo "=== multiplayer: the client folder (client.json: the server and its key) and the site ==="
make_game client multiplayer "$GAME/Build/game-mp"
printf '{"server": "127.0.0.1:7777", "serverKey": "%s"}\n' "$(tr -d '[:space:]' < "$GAME/Build/server/server.pub")" > "$GAME/Build/game-mp/client.json"
publish "$GAME/Build/game-mp" "$GAME/Build/site-mp"
echo "=== multiplayer in Chromium ==="
node "$HERE/smoke.cjs" "$GAME/Build/site-mp" ${THREADS:+--threads}
grep -q "web smoke: server started" "$SERVER_LOG" || { cat "$SERVER_LOG"; echo "ERROR: the server's C# did not run"; exit 1; }
echo "web smoke test (multiplayer over WebSocket) passed"

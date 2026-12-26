#!/usr/bin/env bash
# Tries the server image with a small game (tests/web/SmokeGame), as a Windows build of it: no Linux file in the game's
# folder, mounted read-only. Passes when a missing game and a game of another engine version are refused, the server's
# C# runs, a stop is clean, a new container keeps the database and the server's key and, with --client, the engine's
# client joins and sees the replicated state.
#
#   scripts/docker/smoke.sh <engine folder> <image tag> [--client]
#
# <engine folder>: the one the image was built from (build.sh). Needs docker, python3 and the .NET SDK; --client also
# Xvfb and a Vulkan driver (Mesa's CPU driver is enough: apt install xvfb mesa-vulkan-drivers), and an engine folder with
# the client (one from arm-engine.sh has none).
set -euo pipefail
[ $# -ge 2 ] || { sed -n '7,11s/^# \{0,1\}//p' "$0"; exit 2; }
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
ENGINE="$(cd "$1" && pwd)"
IMAGE="$2"
CLIENT="${3:-}"
WORK="$(mktemp -d)"
CLIENT_PID=
NAME="me-server-smoke-$$"
PORT="${ME_SMOKE_PORT:-17777}"

cleanup() {
    [ -z "$CLIENT_PID" ] || kill "$CLIENT_PID" 2> /dev/null || true
    docker rm -f "$NAME" > /dev/null 2>&1 || true
    docker volume rm "$NAME" > /dev/null 2>&1 || true
    rm -rf "$WORK"
}
trap cleanup EXIT
fail() {
    echo "ERROR: $1"
    echo "--- server log"; docker logs "$NAME" 2>&1 | tail -n 60 || true
    [ ! -f "$WORK/client.out" ] || { echo "--- client log"; tail -n 60 "$WORK/client.out"; }
    exit 1
}
wait_for() {  # text, seconds
    for _ in $(seq 1 $(($2 * 2))); do
        docker logs "$NAME" > "$WORK/server.log" 2>&1
        ! grep -qF "$1" "$WORK/server.log" || return 0
        sleep 0.5
    done
    fail "the server did not log \"$1\" in $2 s"
}

echo "=== the game ==="
cp -r "$REPO/tests/web/SmokeGame" "$WORK/SmokeGame"
# without what the released engine of the image does not have yet (loading screens came after 0.9.1)
rm "$WORK/SmokeGame/Scripts/Client/Loading.cs"
# and a counter of starts in the database: the image's SQLite for Linux, the file in /data
cat > "$WORK/SmokeGame/Scripts/Server/Starts.cs" <<'CS'
using MultiEngine;
namespace WebSmoke;
public sealed class Starts : ServerSystem
{
    public override async void OnStart()
    {
        int starts = await Db.GetAsync<int>("smoke.starts") + 1;
        Db.Set("smoke.starts", starts);
        Log.Info($"server smoke: start {starts}");
    }
}
CS
cat > "$WORK/SmokeGame/Scripts/Server/Directory.Build.targets" <<'XML'
<Project><ItemGroup>
  <Reference Include="MultiEngine.Database"><HintPath>$(MultiEngineDir)bin\managed\MultiEngine.Database.dll</HintPath><Private>false</Private></Reference>
</ItemGroup></Project>
XML
# The .NET the engine is built for, not the one this checkout has moved to. Written into the project: a restore ignores
# -p:TargetFramework.
DOTNET=$(docker run --rm "$IMAGE" sh -c "ls /usr/share/dotnet/shared/Microsoft.NETCore.App" | sort -V | tail -n 1 | cut -d. -f1,2)
sed -i "s#<TargetFramework>.*</TargetFramework>#<TargetFramework>net$DOTNET</TargetFramework>#" "$WORK/SmokeGame/Scripts/Directory.Build.props"
for side in Shared Server Client; do
    dotnet build "$WORK/SmokeGame/Scripts/$side/Game.$side.csproj" -c Release -nologo -v:quiet -p:MultiEngineDir="$ENGINE/"
done
make_game() {  # side, folder
    python3 "$REPO/tests/web/make_game.py" "$ENGINE" "$WORK/SmokeGame" none "$1" multiplayer "$2" "$ENGINE/bin"
}
make_game server "$WORK/server"
# as the Windows editor leaves it: the engine version in game.json, .dll libraries and an .exe
rm "$WORK/server/GameServer" "$WORK/server/"lib*.so*
mkdir -p "$WORK/server/Managed/Database/runtimes/win-x64/native"
cp "$ENGINE/bin/managed/Database/"*.* "$WORK/server/Managed/Database/"
touch "$WORK/server/Managed/Database/runtimes/win-x64/native/e_sqlite3.dll"
touch "$WORK/server/WebSmokeServer.exe" "$WORK/server/me.physics.dll" "$WORK/server/vcruntime140.dll" "$WORK/server/custom.dll"
# the renderer comes with a Windows build that has terrain or water; the ARM image has none, and nothing to warn about
touch "$WORK/server/me.graphics.dll" "$WORK/server/SDL3.dll"
# C++ of the game's own package, for a processor the image is not for (s390x: only the ELF header matters)
printf '\177ELF\2\2\1\0\0\0\0\0\0\0\0\0\0\3\0\26' > "$WORK/server/libother.so"
VERSION=$(docker image inspect -f '{{index .Config.Labels "org.opencontainers.image.version"}}' "$IMAGE")
set_version() {
    python3 - "$WORK/server/game.json" "$1" <<'PY'
import json, sys
game = json.load(open(sys.argv[1]))
game['engineVersion'] = sys.argv[2]
json.dump(game, open(sys.argv[1], 'w'), indent=1)
PY
}
chmod -R a+rX "$WORK"

echo "=== refused: no game, a game of another engine version ==="
if docker run --rm "$IMAGE" > "$WORK/out" 2>&1; then fail "started without a game"; fi
grep -q 'no game in /game' "$WORK/out" || { cat "$WORK/out"; fail "no message about the missing game"; }
set_version 0.0.1
if docker run --rm -v "$WORK/server:/game:ro" "$IMAGE" > "$WORK/out" 2>&1; then fail "started a game of another version"; fi
grep -q "use the image tag 0.0.1" "$WORK/out" || { cat "$WORK/out"; fail "no message about the engine version"; }

echo "=== the server ==="
set_version "$VERSION"
docker run -d --name "$NAME" -v "$WORK/server:/game:ro" -v "$NAME:/data" -p "127.0.0.1:$PORT:7777/udp" "$IMAGE" --map Main > /dev/null
wait_for "server listening on UDP port 7777" 60
wait_for "web smoke: server started" 10
wait_for "server smoke: start 1" 10
grep -q 'custom.dll is for Windows' "$WORK/server.log" || fail "no warning about a Windows-only library"
! grep -qE '(me\.[a-z]+|SDL3)\.dll is for Windows' "$WORK/server.log" || fail "a warning about a library of the engine"
grep -q 'libother.so is for another processor' "$WORK/server.log" || fail "no warning about a library for another processor"
KEY=$(docker exec "$NAME" cat /data/server.pub)

if [ "$CLIENT" = --client ]; then
    echo "=== a client joins ==="
    make_game client "$WORK/client"
    cp "$ENGINE/bin/GameClient" "$ENGINE/bin/"lib*.so* "$WORK/client/"
    cp "$ENGINE/bin/shaders/"*.spv "$WORK/client/shaders/"
    printf '{"server": "127.0.0.1:%s", "serverKey": "%s"}\n' "$PORT" "$(tr -d '[:space:]' <<< "$KEY")" > "$WORK/client/client.json"
    (cd "$WORK/client" && exec timeout -k 5 90 xvfb-run -a ./GameClient --tier=compat --user-data "$WORK/user" > "$WORK/client.out" 2>&1) &
    CLIENT_PID=$!
    for _ in $(seq 1 160); do
        ! grep -hqE 'web smoke: client frame [0-9]+, spin [0-9]' "$WORK/client.out" "$WORK/client/client.log" 2> /dev/null || break
        sleep 0.5
    done
    grep -hE 'web smoke: client frame [0-9]+, spin [0-9]' "$WORK/client.out" "$WORK/client/client.log" 2> /dev/null | head -n 1 | grep . ||
        fail "the client did not see the server's state"
    wait_for "1 player(s)" 5
    kill "$CLIENT_PID" && CLIENT_PID=
fi

echo "=== stop and restart ==="
docker stop -t 20 "$NAME" > /dev/null
wait_for "server stopped" 1
CODE=$(docker inspect -f '{{.State.ExitCode}}' "$NAME")
[ "$CODE" = 0 ] || fail "the server ended with $CODE"
docker rm "$NAME" > /dev/null
docker run -d --name "$NAME" -v "$WORK/server:/game:ro" -v "$NAME:/data" --read-only --tmpfs /server:exec,uid=1654 --tmpfs /tmp "$IMAGE" > /dev/null
wait_for "server listening on UDP port 7777" 60
wait_for "server smoke: start 2" 10
[ "$(docker exec "$NAME" cat /data/server.pub)" = "$KEY" ] || fail "the server's key changed with a new container"
echo "server image smoke test passed"

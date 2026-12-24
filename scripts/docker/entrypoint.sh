#!/bin/sh
# Starts a game's dedicated server in the image (docs/design/server-image.md).
#
# The server expects one folder with its executable, the libraries, the game and what it writes (see GameRuntime.h).
# This puts that folder together in /server on every start:
#   the engine      from the image: the Linux server, whatever platform the game was built for
#   the game        links into /game (never written to, so it can be mounted read-only)
#   what it writes  links into /data (a volume): the database, saved games, the server's key, crash reports
# The arguments go to the server (--map Arena, --websocket-port 7778, ...); a command instead of options is run as it is
# (docker run -it <image> bash).
set -eu
ENGINE=/opt/multi-engine
GAME=/game
DATA=/data
SERVER=/server

case "${1:-}" in
    -* | '') ;;
    *) exec "$@" ;;
esac

fail() { echo "multi-engine-server: $1" >&2; exit 1; }
note() { echo "multi-engine-server: $1" >&2; }
machine() { od -An -tx1 -j18 -N2 "$1" | tr -d ' '; }  # the processor an ELF file is for

[ -f "$GAME/game.json" ] || fail "no game in $GAME. Mount or copy the server folder of a game build (Builds/<Platform>/<Game>Server, the one with game.json) there:
  docker run -v /path/to/MyGameServer:/game:ro -v mygame:/data -p 7777:7777/udp <image>"
[ -r "$GAME/game.json" ] || fail "$GAME/game.json cannot be read by user $(id -u) (chmod -R a+rX the game's folder)"

# The C# in the game and the C++ in the image are two halves of one engine version
version=$(grep -o '"engineVersion" *: *"[^"]*"' "$GAME/game.json" | head -n 1 | sed 's/.*"\([^"]*\)"$/\1/')
if [ -n "$version" ] && [ "$version" != "$ME_ENGINE_VERSION" ]; then
    [ "${ME_IGNORE_ENGINE_VERSION:-}" = 1 ] || fail "the game was built with Multi Engine $version, this image is $ME_ENGINE_VERSION: use the image tag $version (or set ME_IGNORE_ENGINE_VERSION=1)"
    note "warning: the game was built with Multi Engine $version, this image is $ME_ENGINE_VERSION"
fi

for dir in Saved Crashes Profiles; do
    mkdir -p "$DATA/$dir" 2>/dev/null && [ -w "$DATA/$dir" ] ||
        fail "$DATA/$dir cannot be written by user $(id -u). For a folder of the host: chown -R $(id -u):$(id -g) <folder>, or run the container with --user"
done
# a key made before (the public half may be in players' client.json): the server keeps that identity
[ -e "$DATA/server.key" ] || [ ! -f "$GAME/server.key" ] || (umask 077 && cp "$GAME/server.key" "$DATA/server.key")

[ -w "$SERVER" ] || fail "$SERVER cannot be written (with --read-only add: --tmpfs $SERVER:exec,uid=$(id -u))"
find "$SERVER" -mindepth 1 -delete  # a restarted container: the game may have changed

cp "$ENGINE/GameServer" "$SERVER/GameServer"  # a copy: the server finds its folder through its own path
for file in "$ENGINE"/*.so*; do ln -s "$file" "$SERVER/"; done
for dir in Saved Crashes Profiles; do ln -s "$DATA/$dir" "$SERVER/$dir"; done

for file in "$GAME"/*; do
    name=${file##*/}
    case "$name" in
        # another platform's executable and libraries, its .NET; what an earlier run wrote next to the server
        *.exe | *.pdb | *.dylib | dotnet | Managed | Saved | Crashes | Profiles | server.key | server.pub | admin.token) continue ;;
        # C++ of the game's own packages and of services it uses must be there for Linux too
        msvcp*.dll | vcruntime*.dll | concrt*.dll) continue ;;
        # the engine's own come from the image; its renderer and window, which a build may bring, are not used here
        me.*.dll | SDL3.dll | imgui.dll | libme.*.so | libSDL3.so* | libimgui.so) continue ;;
        *.so | *.so.*)
            if [ "$(machine "$file")" != "$(machine "$ENGINE/GameServer")" ]; then
                note "warning: $name is for another processor than this machine ($(uname -m)): what needs it will not work"
                continue
            fi ;;
        *.dll)
            base=${name%.dll}
            [ -e "$ENGINE/lib$base.so" ] || [ -e "$GAME/lib$base.so" ] ||
                note "warning: $name is for Windows and this game has no lib$base.so: what needs it will not work"
            continue ;;
    esac
    [ -e "$SERVER/$name" ] || [ -L "$SERVER/$name" ] || ln -s "$file" "$SERVER/$name"
done

# C#: the game's assemblies, with the Linux database drivers
mkdir "$SERVER/Managed"
for file in "$GAME"/Managed/*; do
    [ "${file##*/}" = Database ] || ln -s "$file" "$SERVER/Managed/"
done
[ ! -d "$GAME/Managed/Database" ] || ln -s "$ENGINE/Managed/Database" "$SERVER/Managed/Database"

cd "$SERVER"
exec ./GameServer --server-key "$DATA/server.key" --admin-token-file "$DATA/admin.token" "$@"

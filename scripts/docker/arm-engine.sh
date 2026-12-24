#!/usr/bin/env bash
# Makes an engine folder for the ARM64 server image (docs/design/server-image.md): compiles the dedicated server of a
# released version on this ARM64 machine and adds the C# of the release, which is the same on every processor.
#
#   scripts/docker/arm-engine.sh <sources of the version> <its unpacked Linux archive> <output folder>
#   scripts/docker/arm-engine.sh ~/multi-engine ~/MultiEngine-0.7.0-linux-x64 ~/MultiEngine-0.7.0-linux-arm64
#
# The sources are a checkout of the tag v<version>; their C# (bin/managed, bin/generators) is replaced.
# Then: build.sh <output folder> <tag>. Needs CMake, ninja and g++.
set -euo pipefail
[ $# -eq 3 ] || { sed -n '2,9s/^# \{0,1\}//p' "$0"; exit 2; }
SOURCES="$(cd "$1" && pwd)"
RELEASE="$(cd "$2" && pwd)"
[ "$(uname -m)" = aarch64 ] || { echo "ERROR: this machine is $(uname -m), not ARM64"; exit 1; }
HEADER=core/include/me/core/EngineVersion.h
cmp -s "$SOURCES/$HEADER" "$RELEASE/$HEADER" || { echo "ERROR: $SOURCES and $RELEASE are not the same engine version"; exit 1; }
mkdir -p "$SOURCES/bin" "$3"
OUT="$(cd "$3" && pwd)"
# cmake --install takes them from there; a game's C# is compiled with the generators (smoke.sh)
for dir in managed generators; do
    rm -rf "$SOURCES/bin/$dir"
    cp -r "$RELEASE/bin/$dir" "$SOURCES/bin/$dir"
done
cmake -S "$SOURCES" -B "$SOURCES/build/linux-arm64-server" -G Ninja -DCMAKE_BUILD_TYPE=Release -DME_BUILD_GRAPHICS=OFF -DME_BUILD_TESTS=OFF
cmake --build "$SOURCES/build/linux-arm64-server" --target GameServer MultiEngineRendezvous me-package
cmake --install "$SOURCES/build/linux-arm64-server" --prefix "$OUT" > /dev/null
echo "Done: $OUT"

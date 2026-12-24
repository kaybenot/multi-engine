#!/usr/bin/env bash
# Builds the dedicated server image (docs/design/server-image.md) from an installed engine for Linux: an unpacked
# release archive, or an own build after "cmake --install build/linux-release --prefix <folder>".
#
#   scripts/docker/build.sh <engine folder> <image tag> [docker build options]
#   scripts/docker/build.sh ~/MultiEngine-0.7.0-linux-x64 multi-engine-server:0.7.0
#
# The image is for the processor the engine's server was compiled for: x64 (linux/amd64) or ARM64 (linux/arm64, made
# with arm-engine.sh).
set -euo pipefail
[ $# -ge 2 ] || { sed -n '2,10s/^# \{0,1\}//p' "$0"; exit 2; }
HERE="$(cd "$(dirname "$0")" && pwd)"
ENGINE="$(cd "$1" && pwd)"
TAG="$2"
shift 2
for f in bin/GameServer bin/managed/Engine.Managed.runtimeconfig.json core/include/me/core/EngineVersion.h; do
    [ -e "$ENGINE/$f" ] || { echo "ERROR: $ENGINE is not an installed engine for Linux ($f is missing)"; exit 1; }
done
# The .NET the engine's C# is built for: the image follows when the engine moves to a newer one
DOTNET=$(python3 -I -c 'import json, sys
print(".".join(json.load(open(sys.argv[1], encoding="utf-8-sig"))["runtimeOptions"]["framework"]["version"].split(".")[:2]))' \
    "$ENGINE/bin/managed/Engine.Managed.runtimeconfig.json")
VERSION=$(sed -n 's/.*kEngineVersion.*"\([^"]*\)".*/\1/p' "$ENGINE/core/include/me/core/EngineVersion.h" | head -n 1)
[ -n "$VERSION" ] || { echo "ERROR: no engine version in EngineVersion.h"; exit 1; }
case "$(od -An -tx1 -j18 -N2 "$ENGINE/bin/GameServer" | tr -d ' ')" in  # e_machine of the ELF header
    3e00) PLATFORM=linux/amd64 ;;
    b700) PLATFORM=linux/arm64 ;;
    *) echo "ERROR: $ENGINE/bin/GameServer is not a program for Linux on x64 or ARM64"; exit 1 ;;
esac
echo "=== Multi Engine $VERSION, .NET $DOTNET, $PLATFORM -> $TAG ==="
docker buildx build --platform "$PLATFORM" --load -f "$HERE/Dockerfile" --build-context scripts="$HERE" \
    --build-arg DOTNET_VERSION="$DOTNET" --build-arg ENGINE_VERSION="$VERSION" -t "$TAG" "$@" "$ENGINE"

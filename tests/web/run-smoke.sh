#!/usr/bin/env bash
# The web smoke test (docs/design/web-builds.md): a small game (SmokeGame/) built for the browser the way the editor's
# Web build does it, then played in headless Chromium. Passes when the local server's C# system runs, its component
# reaches the client's C# system and the page shows no error.
#
#   ./build.sh web            (the engine for the browser: build/web/bin/MultiEngineWeb.o and the .wgsl shaders)
#   ./build.sh release        (bin/managed: Engine.Managed and the packages' assemblies; or dotnet build managed/MultiEngine.sln)
#   tests/web/run-smoke.sh   (ME_WEB_BUILD=<dir> for an engine built elsewhere)
#
# Needs: emsdk 6.0.2 active (source emsdk_env.sh), the .NET 10 SDK with the wasm-tools workload, python3, and Node.js
# with Playwright and its Chromium (npm i playwright && npx playwright install chromium) for the browser part.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ENGINE="$(cd "$HERE/../.." && pwd)"
GAME="$HERE/SmokeGame"
WEB="${ME_WEB_BUILD:-$ENGINE/build/web}"   # ME_WEB_BUILD: another build folder of ./build.sh web
[ -f "$WEB/bin/MultiEngineWeb.o" ] || { echo "ERROR: $WEB/bin/MultiEngineWeb.o not found: ./build.sh web first"; exit 1; }
[ -f "$ENGINE/bin/managed/Engine.Managed.dll" ] || { echo "ERROR: bin/managed not built: ./build.sh release (or dotnet build managed/MultiEngine.sln -c Release)"; exit 1; }

echo "=== the game's C# ==="
for side in Shared Server Client; do dotnet build "$GAME/Scripts/$side/Game.$side.csproj" -c Release -nologo -v:quiet; done

echo "=== the game's client folder (what File > Build makes) ==="
python3 - "$ENGINE" "$GAME" "$WEB" <<'PY'
import glob, json, os, shutil, sys
engine, game, web = sys.argv[1:4]
out = os.path.join(game, 'Build', 'game')
shutil.rmtree(out, ignore_errors=True)
os.makedirs(os.path.join(out, 'Managed'))
packages = [json.load(open(f)) for f in sorted(glob.glob(os.path.join(engine, 'packages', '*', 'package.json')))]
json.dump({'name': 'WebSmoke', 'startupScene': 'Assets/Scenes/Main.scene',
           'settings': {'Player': {'gameType': 'singleplayer', 'startMode': 'auto', 'productName': 'Web Smoke'}},
           'packages': packages}, open(os.path.join(out, 'game.json'), 'w'), indent=1)
shutil.copytree(os.path.join(game, 'Assets'), os.path.join(out, 'Content', 'Assets'))
os.makedirs(os.path.join(out, 'shaders'))
for f in glob.glob(os.path.join(web, 'shaders', '*.wgsl')): shutil.copy(f, os.path.join(out, 'shaders'))
for f in glob.glob(os.path.join(engine, 'bin', 'managed', '*.dll')) + glob.glob(os.path.join(game, 'Library', 'Managed', 'Game.*.dll')):
    if os.path.basename(f).startswith(('Engine.Managed', 'MultiEngine.', 'Game.')): shutil.copy(f, os.path.join(out, 'Managed'))
PY

echo "=== the web project (templates/web) ==="
rm -rf "$GAME/Web" && cp -r "$ENGINE/templates/web" "$GAME/Web"
dotnet publish "$GAME/Web/Game.Web.csproj" -c Release -nologo -v:quiet -o "$GAME/Web/out" -p:MeGame="$GAME/Build/game" -p:MeEngineWeb="$WEB/bin"

echo "=== in Chromium ==="
node "$HERE/smoke.cjs" "$GAME/Web/out/wwwroot"

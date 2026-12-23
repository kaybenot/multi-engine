"""A game folder of the web smoke test (run-smoke.sh) as File > Build makes one: game.json, Content and Managed, plus
the WGSL shaders for the browser's client folder, or the executable and libraries for a dedicated server.

    make_game.py <engine> <game> <web build> <client|server> <singleplayer|multiplayer> <out> [<native bin>]
"""
import array
import glob
import json
import math
import os
import shutil
import sys
import wave

engine, game, web, side, gametype, out = sys.argv[1:7]
native = sys.argv[7] if len(sys.argv) > 7 else ''
shutil.rmtree(out, ignore_errors=True)
os.makedirs(os.path.join(out, 'Managed'))

packages = [json.load(open(f)) for f in sorted(glob.glob(os.path.join(engine, 'packages', '*', 'package.json')))]
if side == 'server':  # the packages this native build has (a server build without graphics leaves some out)
    packages = [p for p in packages if 'runtime' not in p.get('native', []) or os.path.exists(os.path.join(native, 'lib%s.so' % p['id']))]
settings = {'Player': {'gameType': gametype, 'startMode': 'auto', 'productName': 'Web Smoke'},
            'Network': {'webSocket': {'enabled': True, 'port': 7778}}}
json.dump({'name': 'WebSmoke', 'startupScene': 'Assets/Scenes/Main.scene', 'settings': settings, 'packages': packages},
          open(os.path.join(out, 'game.json'), 'w'), indent=1)
shutil.copytree(os.path.join(game, 'Assets'), os.path.join(out, 'Content', 'Assets'))


def tone(name, hz, seconds):  # a sine a quarter of full scale (a whole number of periods: it loops without a click)
    rate = 48000
    samples = array.array('h', (round(8192 * math.sin(2 * math.pi * hz * i / rate)) for i in range(int(rate * seconds))))
    with wave.open(os.path.join(out, 'Content', 'Audio', 'Sources', name), 'wb') as f:
        f.setparams((1, 2, rate, len(samples), 'NONE', ''))
        f.writeframes(samples.tobytes())


# the sounds of the game's two audio events: smoke.cjs listens for these frequencies
shutil.copytree(os.path.join(game, 'Audio'), os.path.join(out, 'Content', 'Audio'))
tone('beep.wav', 440, 0.25)
tone('music.wav', 1000, 5)

if side == 'client':
    os.makedirs(os.path.join(out, 'shaders'))
    for f in glob.glob(os.path.join(web, 'shaders', '*.wgsl')):
        shutil.copy(f, os.path.join(out, 'shaders'))
else:
    for f in glob.glob(os.path.join(native, 'lib*.so*')) + [os.path.join(native, 'GameServer')]:
        shutil.copy(f, out)

# the game's scripts of this side (a client with a local server has the server's too)
if side == 'server':
    scripts = ('Game.Shared.', 'Game.Server.')
elif gametype == 'multiplayer':
    scripts = ('Game.Shared.', 'Game.Client.')
else:
    scripts = ('Game.',)
managed = os.path.join(engine, 'bin', 'managed')
for f in glob.glob(os.path.join(managed, '*.dll')) + glob.glob(os.path.join(managed, '*.json')) + \
        glob.glob(os.path.join(game, 'Library', 'Managed', 'Game.*.dll')):
    name = os.path.basename(f)
    if name.startswith(('Engine.Managed', 'MultiEngine.')) or name.startswith(scripts):
        shutil.copy(f, os.path.join(out, 'Managed'))

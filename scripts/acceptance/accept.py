"""Acceptance check of the photoreal demo: the faults Kamil described, looked for in the finished game on the real card.
  accept.py <game exe> <out folder> [sets: fresh,rest,motion,live,night,switches,upscalers,truth or all; pace] [--only text] [--size 2560x1440] [--slow 1]
Every case saves its pictures and maps; results.json and index.html (a table with pictures) are written after each case. A case passes
only when its worst place does. GI off ("Sky only") from the same place is the control: what moves there too is not GI's fault.
The game's folder is only read; everything is written to the out folder. Stop: create <out>/stop, or end this process (it ends the game)."""
import argparse, atexit, base64, html, io, json, os, shutil, subprocess, sys, time, urllib.request
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import measure as m

p = argparse.ArgumentParser(); p.add_argument('exe'); p.add_argument('out'); p.add_argument('sets', nargs='?', default='all')
p.add_argument('--only', default=''); p.add_argument('--size', default='2560x1440'); p.add_argument('--slow', type=float, default=1); p.add_argument('--port', type=int, default=47391)
p.add_argument('--fps', type=int, default=60); p.add_argument('--places', action='store_true', help='an older demo without x=, yaw= and --pose-log: only its six places')
p.add_argument('--with', dest='extra', default='', help='settings that win over a case\'s own, for looking for a cause: ao=0,contact=0')
p.add_argument('--fake', action='store_true'); A = p.parse_args()
OUT, EXE = os.path.abspath(A.out), os.path.abspath(A.exe); os.makedirs(OUT, exist_ok=True)
AUTO, FOLLOW, POSE, STOP = (os.path.join(OUT, f) for f in ('automation.json', 'follow.txt', 'pose.txt', 'stop'))
web = urllib.request.build_opener(urllib.request.ProxyHandler({})); game = None; results = []; T0 = time.time()

# ---- the game
def start():
    global game
    for f in (AUTO, FOLLOW, POSE, STOP):
        if os.path.exists(f): os.remove(f)
    log = os.path.join(OUT, 'game.log')
    cmd = ([sys.executable] if A.fake else []) + [EXE, '--background', '--background-size', A.size, '--background-fps', str(A.fps), '--automation', AUTO,
           '--remote-profiler', str(A.port), '--user-data', os.path.join(OUT, 'user'), '--follow', FOLLOW, '--clean'] + ([] if A.places else ['--pose-log', POSE])
    game = subprocess.Popen(cmd, cwd=os.path.dirname(EXE), stdout=open(log, 'w'), stderr=subprocess.STDOUT, creationflags=getattr(subprocess, 'BELOW_NORMAL_PRIORITY_CLASS', 0))
    print('game pid', game.pid, flush=True); t = time.time()
    while time.time() - t < 300:
        if game.poll() is not None: sys.exit('the game ended: see game.log')
        if os.path.exists(AUTO) and 'shader warm-up (map Main): done' in open(log, errors='replace').read(): break
        time.sleep(0.5)
    else: sys.exit('the game was not ready after 5 minutes')
    time.sleep(5 * A.slow)
@atexit.register
def stop():
    if game and game.poll() is None: game.terminate()
def wait(s):
    end = time.time() + s * A.slow
    while time.time() < end:
        if os.path.exists(STOP): sys.exit('stopped')
        if game.poll() is not None: sys.exit('the game ended: see game.log')
        time.sleep(min(0.2, max(0, end - time.time())))
_n = 0
def do(line):
    """One line of pairs. The game reads the file four times a second; a counter in the line makes the same words count again."""
    global _n; _n += 1; tmp = FOLLOW + '.tmp'
    open(tmp, 'w').write(line + ',' * (_n % 7))
    for _ in range(50):
        try: os.replace(tmp, FOLLOW); return
        except PermissionError: time.sleep(0.02)
def shot():
    """(the last frame, when it was asked for in ms)"""
    c = json.load(open(AUTO)); t = time.time() * 1000
    r = web.open(urllib.request.Request(f"http://127.0.0.1:{c['port']}/", json.dumps(dict(op='screenshot', maxWidth=4096)).encode(),
                 {'Authorization': 'Bearer ' + c['token'], 'Content-Type': 'application/json'}), timeout=120).read()
    return Image.open(io.BytesIO(base64.b64decode(next(v for v in json.loads(r).values() if isinstance(v, str) and len(v) > 2000)))).convert('RGB'), t

# ---- places (x, y, z, yaw, pitch, fov); yaw 0 looks along -Z, 90 along -X
def look(eye, at, fov=60):
    d = np.subtract(at, eye); return (*eye, float(np.degrees(np.arctan2(-d[0], -d[2]))), float(np.degrees(np.arctan2(d[1], np.hypot(d[0], d[2])))), fov)
VIEWS = dict(door=(10.336, 2.184, -0.451, -18.55, -7.2, 60),             # Kamil's two pictures of 03:48: the red double door
             arcade=look((-8.807, 1.592, -0.858), (-3.004, 2.762, 0.237), 58.5),  # place 1
             aisle=look((-9.0, 1.7, -4.6), (4.0, 1.9, -5.2)),            # the dark aisle behind the columns
             gallery=look((5.2, 7.5, -1.6), (-7, 6.8, 1), 60),           # place 2
             tree=look((2.703, 1.355, 2.111), (-9.668, 2.493, -2.255), 36))
PLACE = dict(arcade=1, gallery=2, tree=3)
def pose(v):
    if A.places: return 'side=0,walk=0,place=%d' % next((n for k, n in PLACE.items() if VIEWS[k] == v), 1)
    return 'side=0,walk=0,turn=0,tilt=0,' + ','.join(f'{k}={x:.4f}' for k, x in zip(('x', 'y', 'z', 'yaw', 'pitch', 'fov'), v))
KAMIL = dict(time=0, preset=0, plants=1, ao=1, contact=0, reflections=1, fog=2, shafts=0, clouds=0, bloom=1, flare=0, dof=0, motionBlur=0, tone=2, path=1, aa=4, scale=3, upscaler=0, textures=3)
HIGH = dict(preset=2, contact=1, lampShadows=1, reflections=2, aa=3)  # how the demo starts, and Kamil's pictures of the door
def settings(**k):  # the preset first: it writes other rows
    s = dict(KAMIL, **k); first = [('time', s.pop('time')), ('preset', s.pop('preset'))]; return ','.join(f'{a}={b}' for a, b in first + list(s.items())) + (',' + A.extra if A.extra else '')
GI = {0: 'Sky only', 1: 'Light probes', 2: 'Screen space', 3: 'Surface cache', 4: 'Ray traced', 5: 'Screen space + probes'}; Q = ('Low', 'Medium', 'High', 'Ultra'); TIMES = {0: 'noon', 1: 'golden hour', 2: 'overcast', 3: 'night'}
def called(gi, q): return GI[gi] + ('' if gi in (0, 1) else ' ' + Q[q])

# ---- results
def slug(s): return ''.join(c if c.isalnum() else '-' for c in s.lower()).strip('-')
_log = 0
def refused():
    """Settings the game did not take since the last case (its log says so): what was measured then is something else."""
    global _log
    with open(os.path.join(OUT, 'game.log'), errors='replace') as f: f.seek(_log); new = f.read(); _log = f.tell()
    return sorted({l.strip()[:160] for l in new.splitlines() if 'not possible here' in l or 'no such setting' in l or 'write it as name=number' in l or "light profile has no '" in l})
def note(kind, name, limit, ok, values, pictures=(), control=False):
    no = refused(); name += f' with {A.extra}' if A.extra else ''
    if no: print('INVALID', kind, '|', name, '| not accepted by the game:', no, flush=True); results.append(dict(kind=kind, name=name, limit=limit, ok=None, invalid=no, values=values, pictures=[], minute=round((time.time() - T0) / 60, 1))); return
    results.append(dict(kind=kind, name=name, limit=limit, ok=None if control else bool(ok), values=values, pictures=[os.path.basename(x) for x in pictures], minute=round((time.time() - T0) / 60, 1)))
    print(('control' if control else 'pass   ' if ok else 'FAIL   '), kind, '|', name, '|', values, flush=True)
    json.dump(results, open(os.path.join(OUT, 'results.json'), 'w'), indent=1)
    rows = ''.join(f"<tr class={'c' if r['ok'] is None else 'p' if r['ok'] else 'f'}><td>{html.escape(r['kind'])}<td>{html.escape(r['name'])}<td>{'INVALID ' + str(r['invalid']) if r.get('invalid') else 'control' if r['ok'] is None else 'pass' if r['ok'] else 'FAIL'}"
                   f"<td>{html.escape(r['limit'])}<td>{html.escape(json.dumps(r['values']))}<td>{''.join(f'<a href={x}><img src={x} height=120></a> ' for x in r['pictures'])}" for r in results)
    open(os.path.join(OUT, 'index.html'), 'w', encoding='utf-8').write('<meta charset=utf-8><style>body{font:14px sans-serif;background:#222;color:#eee}td{padding:4px 8px;vertical-align:top}.f{background:#522}.p{background:#243}.c{color:#aaa}a{color:#9cf}</style><table>' + rows + '</table>')
import re
def wanted(name): return bool(re.search(A.only.lower(), name.lower()))
def path(name, end): return os.path.join(OUT, slug(name) + end)

# ---- the checks
PLAIN = ',tone=0,colorAdjustments.contrast=0,colorAdjustments.saturation=0,bloom=0,vignette.intensity=0,exposure.compensation=0'  # a picture the light can be read from
UNPLAIN = 'exposure.minEV=5,exposure.maxEV=14.5,exposure.compensation=0.7,colorAdjustments.contrast=4,colorAdjustments.saturation=5,vignette.intensity=0.18'
def rest():
    """Spots that come and go while the camera stands: 24 pictures, one a second."""
    every, few = [(3, 1), (3, 0), (3, 2), (2, 2), (2, 0), (4, 2), (1, 0), (5, 2)], [(3, 1), (2, 2), (4, 2)]
    for view, t, cases in (('door', 0, every), ('aisle', 0, every), ('door', 3, every), ('arcade', 0, few), ('gallery', 0, few), ('arcade', 3, few), ('aisle', 3, few)):
        still = None
        for gi, q in [(0, 0)] + cases:
            name = f'{called(gi, q)}, {view}, {TIMES[t]}'
            if gi and not wanted(name) or (not gi and not any(wanted(f'{called(*c)}, {view}, {TIMES[t]}') for c in cases)): continue
            do(settings(**HIGH, time=t, gi=gi, giQuality=q) + ',' + pose(VIEWS[view])); wait(14); images = []
            for _ in range(24): t1 = time.time(); images.append(shot()[0]); wait(max(0, 1 - (time.time() - t1)))
            b = [m.blocks(i) for i in images]; plain, map1 = m.spots(b, 1, still and still[0]); up, map4 = m.spots(b, 4, still and still[1], step=4.0)
            if not gi: still = (map1, map4)
            files = [path(name, e) for e in ('-series.jpg', '-map.png', '.png')]
            low, high = map(int, (np.argmin([x[map4 >= map4.max() * 0.9].mean() for x in [m.lightness(c, 4) for c in b]]), np.argmax([x[map4 >= map4.max() * 0.9].mean() for x in [m.lightness(c, 4) for c in b]])))
            m.sheet([images[low], images[high]] + images[::4], files[0], 2, 1200, labels=['worst spot dark', 'worst spot bright'] + [f'{i} s' for i in range(0, 24, 4)], marks=up['at']); m.heat(map4, files[1]); images[0].save(files[2])
            note('Spots at rest', name, 'worst < 3 L*, brightened 4x: no spot of 4 L*', plain['worst'] < 3 and up['places'] == 0, dict(plain=plain, brightened=up), files, control=not gi)

PATHS = dict(turn=(look((-3.0, 1.7, -1.0), (6, 2.2, 0.5)), 'turn', -60, 3.0, 8),      # out of the sunny court towards the dark aisle and door
             columns=(look((-9.0, 1.7, -4.9), (-9.0, 1.9, 5)), 'side', -1.5, 8.0, 8),  # along the columns, looking across the court
             gallery=(look((-8.0, 7.3, -4.9), (-8.0, 7.0, 5)), 'side', -1.5, 8.0, 9),
             tree=(VIEWS['tree'], 'side', 0.25, 6.0, 8))                               # begin, what moves, how fast, seconds, exposure (EV)
def poses():
    rows = []
    for l in open(POSE).read().split('\n')[:-1]:
        v = l.split()
        if len(v) == 6 and v[0].isdigit(): rows.append([float(x) for x in v])
    return np.array(rows)
_back = None
def taken_from(at, im, fov):
    """The pose the picture was taken from: the screenshot stops the game, so it is one of the last frames before the gap in the log. Which
    one is found once, by going back to each and comparing."""
    global _back; time.sleep(0.7); log = poses(); gaps = np.flatnonzero((np.diff(log[:, 0]) > 150) & (log[1:, 0] > at)); i = int(gaps[0]) if len(gaps) else min(int(np.searchsorted(log[:, 0], at)), len(log) - 1)
    if _back is None:
        off = {}
        for k in range(4): do(pose((*log[max(i - k, 0), 1:6], fov))); wait(3); a, b = (np.asarray(x, np.float32) for x in (im, shot()[0])); off[k] = float(np.abs(a - b).mean())
        _back = min(off, key=off.get); print('the picture is', _back, 'frames before the gap; difference per frame', off, flush=True)
    return tuple(float(x) for x in log[max(i - _back, 0), 1:6])
def expose(gi, q, way):
    """The exposure (EV) that shows this method's light on this path in the middle of the range: nothing burnt, nothing black."""
    begin, what, speed, seconds, ev = PATHS[way]; f = speed * seconds / 2; x, y, z, yaw, pitch, fov = begin; r = np.radians(yaw)
    for _ in range(3):
        do(settings(gi=gi, giQuality=q) + f',exposure.minEV={ev:.2f},exposure.maxEV={ev:.2f},' + pose((x, y, z, yaw + f, pitch, fov) if what == 'turn' else (x + f * np.cos(r), y, z - f * np.sin(r), yaw, pitch, fov))); wait(6 if _ == 0 else 2)
        middle = float(np.median(m.blocks(shot()[0]) @ m.W)); ev = float(np.clip(ev + np.clip(np.log2(max(middle, 1e-4) / 0.1), -4, 4), 1, 15))
        if 0.05 < middle < 0.2: break
    return round(ev, 1)
def motion():
    """Pictures taken while the camera moves against the settled ones from exactly the same places. A screenshot stops the game for half a
    second, and the camera jumps after it: so every picture has a run of its own, 1.5 s of undisturbed motion with the picture at the end.
    The exposure is fixed per method: what changes is the light, not the camera's eye."""
    for way, (begin, what, speed, seconds, ev) in PATHS.items():
        base, cases = None, [(2, 0), (2, 2), (2, 3), (3, 0), (3, 2), (4, 2), (1, 0), (5, 2)]
        for gi, q in [(0, 0)] + cases:
            name = f'{called(gi, q)}, {way}'
            if gi and not wanted(name) or not gi and not any(wanted(f'{called(*c)}, {way}') for c in cases): continue
            ev = expose(gi, q, way); do(settings(gi=gi, giQuality=q) + f',exposure.minEV={ev},exposure.maxEV={ev},' + pose(begin)); wait(5); values, maps, pairs = [], [], []
            for until in np.linspace(min(1.5, seconds), seconds, 5):
                for again in range(4):
                    f = speed * (until - 1.5); x, y, z, yaw, pitch, fov = begin; r = np.radians(yaw)
                    do(pose((x, y, z, yaw + f, pitch, fov) if what == 'turn' else (x + f * np.cos(r), y, z - f * np.sin(r), yaw, pitch, fov))); wait(3)
                    t = time.time() * 1000; do(f'{what}={speed}'); wait(1.5 + 0.15); im, at = shot(); do('side=0,walk=0,turn=0,tilt=0'); wait(0.5)
                    # the screenshot stops the game once, for half a second; if the computer stopped it too, the picture is not worth comparing
                    log = poses(); step = np.diff(log[:, 0]); late = step[(log[:-1, 0] > t) & (log[:-1, 0] < at + 3000)]; late = late[late > 150]
                    if len(late) <= 1 and late.sum() < 1500: break
                    print('taken again: the game stood still for', late, 'ms', flush=True)
                else: print('INVALID Motion |', name, 'at', round(until, 1), 's: the computer keeps stopping the game; without this picture', flush=True); continue
                here = taken_from(at, im, fov); do(pose((*here, fov))); wait(4); ref = shot()[0]
                im, ref, off = m.align(im, ref); v, d = m.moving(im, ref); values.append(dict(v, shift=off)); maps.append(d); pairs += [im, ref]
            if len(values) < 3: results.append(dict(kind='Motion', name=name, limit='', ok=None, invalid=['the computer keeps stopping the game'], values={}, pictures=[], minute=round((time.time() - T0) / 60, 1))); continue
            sides = ('left', 'right', 'top', 'bottom'); far = lambda k: max((v[k] for v in values), key=abs)
            w = dict(ev=ev, whole=far('whole'), dark=far('dark'), darkest=min(v['darkest'] for v in values), brightest=max(v['brightest'] for v in values), flicker=max(v['flicker'] for v in values), noise=max(v['noise'] for v in values),
                     pumping=round(max(v['dark'] for v in values) - min(v['dark'] for v in values), 1), **{k: far(k) for k in sides})
            file = path(name, '-motion.jpg'); m.sheet(pairs, file, 2, 1100, labels=sum([[f'moving {json.dumps(v)}', 'settled'] for v in values], [])); worst = int(np.argmax([np.abs(d).max() for d in maps])); hm = path(name, '-motion-map.png'); m.heat(np.abs(maps[worst]), hm)
            if not gi: base = w; note('Motion', name, '', True, w, [file, hm], control=True); continue
            b = base or dict.fromkeys(w, 0); ok = dict(dark=abs(w['dark'] - b['dark']) < 3, darkest=w['darkest'] > b['darkest'] - 8, brightest=w['brightest'] < b['brightest'] + 8, edge=all(abs(w[k] - b[k]) < 3 for k in sides), pumping=w['pumping'] < b['pumping'] + 3,
                                flicker=w['flicker'] < b['flicker'] + 3, noise=w['noise'] < b['noise'] + 3)
            note('Motion', name, 'against Sky only: dark places 3 L* either way, worst place 8, each side of the picture 3, pumping 3, flicker of single spots 3, noise 3 steps', all(ok.values()), dict(w, broken=[k for k, v in ok.items() if not v]), [file, hm])
    do('exposure.minEV=5,exposure.maxEV=14.5')

# What the camera does, as (command, frames at 60 a second); after the last command it stands. The faults of motion come with speed: a
# flick of the mouse uncovers half the picture in a few frames, a slow step sideways lets every pixel's history slide over its neighbours.
LIVE = dict(flick=((10.336, 2.184, -0.451, 41.45, -7.2, 60), [('turn=-180', 20)], 8),                      # the mouse: 60 degrees in a third of a second, to the red door
            shake=(look((-9.0, 1.7, -4.6), (4.0, 1.9, -5.2)), [('turn=100', 15), ('turn=-100', 30), ('turn=100', 15)], 7),   # looking to and fro in the aisle
            walk=(look((-9.0, 1.7, -4.6), (4.0, 1.9, -5.2)), [('walk=2.5', 60)], 7),
            columns=(look((-9.0, 1.7, -4.9), (-9.0, 1.9, 5)), [('side=-3', 60)], 8),
            slow=(look((-3.0, 1.6, -0.9), (3.0, 2.4, 0.2)), [('side=0.5', 60)], 8))
def series(name, moves, after):
    """Consecutive frames at 60 a second, while `moves` run and `after` frames longer: [(picture file, pose)], and the first frame that stands.
    The game takes them itself (its clock waits for the pictures), so nothing is missing and nothing jumps."""
    folder = os.path.join(OUT, 'frames', slug(name)); shutil.rmtree(folder, ignore_errors=True); os.makedirs(folder); total = 30 + sum(n for _, n in moves) + after
    def ask(**k):
        c = json.load(open(AUTO)); return json.loads(web.open(urllib.request.Request(f"http://127.0.0.1:{c['port']}/", json.dumps(k).encode(), {'Authorization': 'Bearer ' + c['token'], 'Content-Type': 'application/json'}), timeout=120).read())
    ask(op='series', folder=folder, frames=total, step=1 / 60); due = 10; lines = []
    for line, n in moves + [('side=0,walk=0,turn=0,tilt=0', 0)]: lines.append((due, line)); due += n
    while True:
        s = ask(op='status')['series']
        if s.get('error'): sys.exit('series: ' + s['error'])
        if lines and s['done'] >= lines[0][0]: do(lines.pop(0)[1])
        if s['done'] >= s['frames']: break
        if game.poll() is not None: sys.exit('the game ended: see game.log')
        time.sleep(0.005)
    time.sleep(0.3); log = poses(); files = [os.path.join(folder, f'{i:04d}.ppm') for i in range(total)]; at = [os.path.getmtime(f) * 1000 for f in files]
    rows = np.searchsorted(log[:, 0], at) - 1; rows = np.clip(int(np.median(rows - np.arange(total))) + np.arange(total), 0, len(log) - 1)  # (one line a frame; file times shake)
    here = [tuple(float(x) for x in log[max(r, 0), 1:6]) for r in rows]
    moved = [i for i in range(1, total) if here[i] != here[i - 1]]
    return files, here, log, rows, (moved[0], moved[-1]) if moved else (0, 0)
_lag = None
def live():
    """Flicker as a player sees it: every frame while the camera moves, and the first second and a half after it stops. Each frame in motion is
    set against the settled picture of its own pose; what is left over is the light's error, and that must not jump from frame to frame."""
    global _lag
    for way, (begin, moves, ev) in LIVE.items():
        base = None; cases = [(2, 0), (2, 1), (2, 2), (3, 0), (3, 1), (3, 2), (4, 2)]
        for gi, q in [(0, 0)] + cases:
            name = f'{called(gi, q)}, {way}'
            kept = f'live-base-{way}.npz'
            if not gi and any(wanted(f'{called(*c)}, {way}') for c in cases) and os.path.exists(kept): base = dict(np.load(kept)); print('Sky only from the run before:', way, flush=True); continue
            if gi and not wanted(name) or not gi and not any(wanted(f'{called(*c)}, {way}') for c in cases): continue
            fov = begin[5]; do(settings(gi=gi, giQuality=q) + f',exposure.minEV={ev},exposure.maxEV={ev},' + pose(begin)); wait(40 if gi == 3 else 10)  # (the cache takes its time after a switch)
            for again in range(5):  # the game reads its orders every 16th frame: a stop read one turn late makes a longer movement that ends elsewhere, which must not be compared with another run
                files, here, log, rows, (first, last) = series(name, moves, 90); want = sum(round(n / 16) * 16 for _, n in moves); print(way, 'moved', last - first + 1, 'frames, meant', want, flush=True)
                if abs(last - first + 1 - want) <= 1: break
                do(pose(begin)); wait(6)
            else: note('Live', name, 'the movement has its length', False, dict(moved=last - first + 1, meant=want), []); continue
            load = lambda f: Image.open(f).convert('RGB')
            def settled(p, seconds=3): do(pose((*p, fov))); wait(seconds); return shot()[0]
            if _lag is None:  # how many frames the picture is behind the pose log: once, by going there
                k = (first + last) // 2; im = np.asarray(load(files[k]), np.float32); off = {}
                for n in range(3): off[n] = float(np.abs(im - np.asarray(settled(tuple(float(x) for x in log[rows[k] - n, 1:6])), np.float32)).mean())
                _lag = min(off, key=off.get); print('the picture is', _lag, 'frames behind the pose log', off, flush=True)
            pose_of = lambda i: tuple(float(x) for x in log[rows[i] - _lag, 1:6]); focal = Image.open(files[0]).height / 2 / np.tan(np.radians(fov / 2))
            # after the stop: every frame against the same settled picture
            settled(pose_of(len(files) - 1), 6); rest = [m.blocks(shot()[0]) for _ in range(4)]; ref = np.mean(rest, 0); stop = last + 1 + _lag; stands = range(stop, len(files))
            after = np.stack([m.off(m.blocks(load(files[i])), ref) for i in stands]); motion, middle = [], (first + last) // 2 + _lag
            for window in (range(middle - 4, middle + 4), range(stop - 8, stop)):
                errors, before, way_x = [], None, None
                for i in window:
                    im, r, _ = m.align(load(files[i]), settled(pose_of(i))); e = m.off(m.blocks(im), m.blocks(r))
                    # (every block follows its place in the world: an error that stands still on a wall must not count as a jump when the wall slides by)
                    guess = 0 if before is None else focal * np.tan(np.radians(pose_of(i)[3] - pose_of(i - 1)[3])); way_x = m.follow(before, r, guess, way_x); before = r
                    errors.append(m.carried(e, way_x))
                h, w = min(e.shape[0] for e in errors), min(e.shape[1] for e in errors); motion.append(np.stack([e[:h, :w] for e in errors]))
            v, maps = m.live(motion, after, base)
            if not gi: base = maps; np.savez(kept, **maps)
            i0 = middle - 4; at = v.pop('at_motion'); at2 = v.pop('at_after'); pics = [path(name, e) for e in ('-in-motion.jpg', '-after-stop.jpg', '-map.png')]
            m.strip([load(files[i]) for i in range(i0, i0 + 8)], at, pics[0]); m.strip([load(files[stop + k]) for k in (0, 1, 2, 3, 6, 12, 24, 48)], at2, pics[1]); m.heat(np.vstack([maps['motion'], maps['after']]), pics[2])
            whole = [('settled', shot()[0])] + [(('moving ' if k < 0 else 'stop ') + f'{k:+d}', load(files[stop + k])) for k in (-20, -14, -8, -4, -2, 0, 2, 4, 6, 9, 12, 18, 24, 36, 48, 66, 88) if 0 <= stop + k < len(files)]
            for k, i in whole: i.resize((i.width // 2, i.height // 2), Image.BOX).save(path(f'{name} whole {k}', '.jpg'), quality=93)
            m.sheet([i for _, i in whole], path(name, '-whole.jpg'), 6, 640, 1.0, [k for k, _ in whole])
            note('Live', name, 'moving: under 1 % of the picture jumps to and fro by 3 L*, under 2 % is off by 6; after the stop: under 0.5 % jumps, right within 0.3 s', v['jumps'] < 1 and v['off'] < 2 and v['jumps_after'] < 0.5 and v['settles'] <= 0.3, dict(v, ev=ev), pics, control=not gi)
            shutil.rmtree(os.path.dirname(files[0]), ignore_errors=True)
    do('exposure.minEV=5,exposure.maxEV=14.5')

def night():
    """Light of the day that stays after a change to night, against a night whose light was thrown away and made anew."""
    for view in ('arcade', 'door'):
        for gi, q in [(2, 2), (3, 0), (3, 2), (4, 2), (1, 0), (5, 2)]:
            name = f'{called(gi, q)}, {view}'
            if not wanted(name): continue
            do(settings(time=0, gi=gi, giQuality=q) + ',' + pose(VIEWS[view])); wait(10); do(settings(time=3, gi=gi, giQuality=q)); series = []
            for s in (2, 5, 10): wait(s - (series[-1][0] if series else 0)); series.append((s, shot()[0]))
            do(settings(time=3, gi=0, giQuality=q)); wait(4); do(settings(time=3, gi=gi, giQuality=q)); wait(16); ref = shot()[0]
            d = {s: m.moving(im, ref)[0] for s, im in series}; file = path(name, '-night.jpg'); m.sheet([i for _, i in series] + [ref], file, 2, 1000, labels=['2 s', '5 s', '10 s', 'night from the start'])
            note('Noon to night', name, 'after 5 s: whole picture 3 L*, worst place 8', abs(d[5]['whole']) < 3 and d[5]['brightest'] < 8 and d[5]['darkest'] > -8, d, [file])
    seen = {}  # a night that is wrong from the start passes above: so the methods' settled nights are compared with each other
    for gi, q in [(4, 2), (3, 0), (3, 1), (3, 2), (2, 2), (1, 0), (5, 2)]:
        name = f'{called(gi, q)}, arcade'
        if gi != 4 and not wanted(name): continue
        got = []
        for ev in (8, 5, 2, -1):
            do(settings(time=3, gi=gi, giQuality=q, fog=0) + PLAIN + f',exposure.minEV={ev},exposure.maxEV={ev},' + pose(VIEWS['arcade'])); wait(3.5 if got else 14); im = shot()[0]; got.append(scene_light(im, ev))
        with np.errstate(all='ignore'): g = np.stack(got); L = np.where(got[-1] == 0, 0.01, np.nanmean(np.where(g > 0, g, np.nan), 0))
        seen[name] = L; first = next(iter(seen.values())); use = np.isfinite(L) & np.isfinite(first) & (first < np.nanpercentile(first, 70)); d = np.log2(np.maximum(L, 0.01) / np.maximum(first, 0.01))[use]
        f = path(name, '-night-light.png'); im.save(f); v = dict(middle=round(float(np.median(d)), 2), darkest_tenth=round(float(np.percentile(d, 10)), 2), brightest_tenth=round(float(np.percentile(d, 90)), 2), light=round(float(np.median(L[use])), 3))
        glow = np.isfinite(L) & np.isfinite(first) & (L > 8 * np.maximum(m.dilate_max(np.nan_to_num(first), 2), 0.02)); v['glowing_patch'] = max((c[0] for c in m.components(glow)), default=0)
        note('Night, methods alike', name, 'in the shade against Ray traced: middle within 1 stop, tenths within 2, no patch of 2 blocks 3 stops over all that is near it', abs(v['middle']) < 1 and v['darkest_tenth'] > -2 and v['brightest_tenth'] < 2 and v['glowing_patch'] < 2, v, [f], control=gi == 4)
    do(UNPLAIN); wait(2)

def scene_light(im, ev):
    """Luminance in cd/m2 of every 32 x 32 block, from a picture at a fixed exposure with the Neutral curve (which is a straight line up to
    three quarters of white, less a small toe: both undone here). 0 where the picture is too dark to say, None where a pixel is too bright."""
    a = m.linear(im); low = a.min(2); toe = np.where(low < 0.04, np.sqrt(np.maximum(low, 0) / 6.25) - low, 0.04)[..., None]; n = 32
    h, w = a.shape[0] // n, a.shape[1] // n; top = a[:h * n, :w * n].max(2).reshape(h, n, w, n).max((1, 3)); v = ((a + toe) @ m.W)[:h * n, :w * n].reshape(h, n, w, n).mean((1, 3))
    return np.where(top > 0.74, np.nan, np.where(v < 0.012, 0, v * 1.2 * 2.0 ** ev))
def truth():
    """The light against a path tracer's picture of the same place (truth.npz, made in the cloud: the demo's geometry with every
    material's average color, sun and sky as at noon). Sunlit places, which no GI method changes much, give the scale."""
    known = np.load(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'truth.npz'))
    plain = PLAIN
    fit = []  # sunlit stone in three places, bright enough that no pixel is cut off
    for view in ('arcade', 'tree', 'gallery'):
        do(settings(**HIGH, gi=3, giQuality=1, fog=0) + plain + ',exposure.minEV=17,exposure.maxEV=17,' + pose(VIEWS[view])); wait(9); L = scene_light(shot()[0], 17); t = known[view]; h, w = L.shape
        n = np.asarray(Image.fromarray(t).resize((w, h), Image.BOX)); low, high = (np.asarray(Image.fromarray(f).resize((w, h), Image.BOX)) for f in (-m.dilate_max(-t), m.dilate_max(t)))
        even = (n > 0.3 * known['sunlit']) & (low > 0.6 * n) & (high < 1.6 * n) & (L > 0); fit.append(L[even] / n[even]); print('scale from', view, int(even.sum()), 'blocks', np.percentile(fit[-1], [10, 50, 90]).round() if even.sum() else '', flush=True)
    scale = float(np.median(np.concatenate(fit))); print('scale', scale, '(sun 110000 lux; 3.5 in the path tracer is light over pi: 10000 without the air)', flush=True)
    for view in ('arcade', 'tree', 'gallery', 'aisle', 'door'):
        t = np.kron(known[view], np.ones((1, 1)))
        for gi, q in [(0, 0), (2, 2), (2, 0), (3, 1), (3, 2), (4, 2), (1, 0), (5, 2)]:
            if gi and not wanted(f'{called(gi, q)}, {view}'): continue
            got = []
            for i, ev in enumerate((14, 11, 8, 5, 2)):
                do(settings(**HIGH, gi=gi, giQuality=q, fog=0) + plain + f',exposure.minEV={ev},exposure.maxEV={ev},' + pose(VIEWS[view])); wait(9 if i == 0 else 3.5); got.append(scene_light(shot()[0], ev))
            # 0 only where even the longest exposure stayed dark; None where every exposure was too dark or had a pixel cut off (sun between leaves)
            with np.errstate(all='ignore'): g = np.stack(got); demo = np.where(got[-1] == 0, 0, np.nanmean(np.where(g > 0, g, np.nan), 0))
            h, w = demo.shape; ref = np.asarray(Image.fromarray(t.astype(np.float32)).resize((w, h), Image.BOX))
            np.save(path(f'light {called(gi, q)} {view}', '.npy'), demo.astype(np.float32))
            shade = ref < 0.1 * known['sunlit']; a, b = m.smooth(np.nan_to_num(demo, nan=0)), m.smooth(ref * scale); d = np.log2(np.maximum(a, 0.05) / np.maximum(b, 0.05)); lit = shade & (b > 0.3); use = lit & ~m.dilate(~np.isfinite(demo)); read = float(use.sum() / max(lit.sum(), 1))
            if use.sum() < 30: note('Against the path tracer', f'{called(gi, q)}, {view}', 'readable at all', lit.sum() < 30, dict(blocks=int(use.sum()), shaded=int(lit.sum())), control=not gi or lit.sum() < 30); continue
            v = dict(middle=round(float(np.median(d[use])), 2), darkest_tenth=round(float(np.percentile(d[use], 10)), 2), brightest_tenth=round(float(np.percentile(d[use], 90)), 2), blocks=int(use.sum()), read=round(read * 100))
            # sunny: sun in the demo with every method that the reference has not (leaves); a block no exposure could read counts with a glowing one beside it
            sunny = np.asarray(Image.fromarray(known['sunny_' + view]).resize((w, h), Image.NEAREST)); glow = ~sunny & np.isfinite(demo) & (np.nan_to_num(demo) > 8 * np.maximum(m.dilate_max(ref, 2) * scale, 0.3)); glow |= m.dilate(glow) & ~np.isfinite(demo) & ~sunny; groups = m.components(glow); v['glowing_patch'] = max((c[0] for c in groups), default=0)  # blocks
            f, g = path(f'truth {called(gi, q)} {view}', '.jpg'), path(f'truth {called(gi, q)} {view}', '-map.png'); show = lambda x: Image.fromarray((np.clip(np.nan_to_num(x) / (np.percentile(b, 70) * 2.5 + 1e-6), 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)).convert('RGB').resize((w * 12, h * 12), Image.NEAREST)
            m.sheet([show(a), show(b)], f, 2, w * 12, 1.0, ['demo', 'path tracer']); e = np.where(use, np.clip(d / 3, -1, 1), 0); Image.fromarray((np.stack([0.5 + e / 2, 0.5 - np.abs(e) / 2, 0.5 - e / 2], -1) * 255).astype(np.uint8)).resize((w * 8, h * 8), Image.NEAREST).save(g)
            note('Against the path tracer', f'{called(gi, q)}, {view}', 'in the shade, stops: middle within 0.7, the darkest and brightest tenth within 1.5; at least 60 % of it readable (tree 50 %); no patch of 2 blocks 3 stops over all that is near it', read >= (0.5 if view == 'tree' else 0.6) and v['glowing_patch'] < 2 and abs(v['middle']) < 0.7 and v['darkest_tenth'] > -1.5 and v['brightest_tenth'] < 1.5, v, [f, g], control=not gi)
    do(UNPLAIN); wait(2)

def sharp(im):  # the fine detail of every 32 x 32 block
    g = np.asarray(im, np.float32) @ m.W; e = np.abs(np.diff(g, axis=1))[:-1] + np.abs(np.diff(g, axis=0))[:, :-1]; h, w = e.shape[0] // 32 * 32, e.shape[1] // 32 * 32
    return e[:h, :w].reshape(h // 32, 32, w // 32, 32).mean((1, 3))
def switches():
    """Options that must be seen: AO, both fogs, depth of field, motion blur."""
    def at(view, line, seconds=6): do(line + ',' + pose(VIEWS[view])); wait(seconds); return shot()[0]
    if wanted('ambient occlusion'):
        for gi, q in ((0, 0), (2, 2), (3, 0), (3, 2), (4, 2)):
            for view in ('arcade', 'tree'):
                on, off = (at(view, settings(gi=gi, giQuality=q, ao=a), 9) for a in (1, 0)); d = m.lightness(m.blocks(off, 8)) - m.lightness(m.blocks(on, 8)); part = float((d > 3).mean() * 100); f = path(f'ao {called(gi, q)} {view}', '.jpg')
                m.sheet([on, off], f, 2, 1280, 1.0, ['on', 'off']); note('AO', f'{called(gi, q)}, {view}', 'at least 5 % of the picture 3 L* darker (not over 60 %), corners 8 L*', 5 <= part <= 60 and np.percentile(d, 99.5) >= 8, dict(percent=round(part, 1), strongest=round(float(np.percentile(d, 99.5)), 1), brighter=round(float(np.percentile(d, 0.5)), 1)), [f])
    if wanted('fog'):
        for t in (0, 1):
            for view in ('arcade', 'gallery'):
                off, simple, volume = (at(view, settings(time=t, gi=3, giQuality=1, fog=f), 9) for f in (0, 1, 2)); L = [m.lightness(m.smooth(m.blocks(i))) for i in (off, simple, volume)]; dark = L[0] <= np.percentile(L[0], 25)
                v = dict(simple_lifts_dark=round(float((L[1] - L[0])[dark].mean()), 1), volumetric_lifts_dark=round(float((L[2] - L[0])[dark].mean()), 1), contrast=[round(float(np.percentile(x, 95) - np.percentile(x, 5)), 1) for x in L],
                         between_them=round(float(np.percentile(np.abs((L[2] - L[1]) - np.median(L[2] - L[1])), 90)), 1)); f = path(f'fog {view} {TIMES[t]}', '.jpg'); m.sheet([off, simple, volume], f, 3, 1000, 1.0, ['off', 'simple', 'volumetric'])
                note('Fog', f'{view}, {TIMES[t]}', 'dark places lifted < 6 L*, contrast kept > 85 %, the two differ > 3 L* beyond an even veil', max(v['simple_lifts_dark'], v['volumetric_lifts_dark']) < 6 and min(v['contrast'][1:]) > 0.85 * v['contrast'][0] and v['between_them'] > 3, v, [f])
    if wanted('depth of field'):
        for view in ('tree', 'arcade'):
            im = [at(view, settings(gi=3, giQuality=1, dof=k, aa=3), 7) for k in (0, 1, 2)]; s = [sharp(i) for i in im]; use = s[0] > np.percentile(s[0], 50); v = {n: round(float(np.percentile((s[k] / s[0])[use], 15)), 2) for k, n in ((1, 'simple'), (2, 'bokeh'))}
            f = path(f'dof {view}', '.jpg'); m.sheet(im, f, 3, 1000, 1.0, ['off', 'simple', 'bokeh']); note('Depth of field', view, 'the blurred part of the picture keeps < 60 % of its fine detail', max(v.values()) < 0.6, v, [f])
    if wanted('motion blur'):
        im, s = [], []
        for k in (0, 1, 2):
            begin = VIEWS['arcade'] if A.places else PATHS['columns'][0]
            do(settings(gi=3, giQuality=1, motionBlur=k, aa=3) + ',' + pose(begin)); wait(7); do('side=2.5' if A.places else 'turn=40'); wait(1.0); taken, t = shot(); do('side=0,turn=0'); wait(1.5)
            if not A.places:  # the same place at rest: only what is left of its fine detail counts
                log = poses(); do(pose((*(float(np.interp(t + 1000 / A.fps, log[:, 0], log[:, c])) for c in range(1, 6)), begin[5]))); wait(2.5)
            still = shot()[0]; ratio = sharp(taken) / np.maximum(sharp(still), 0.3); im += [taken, still]; s.append(float(np.median(ratio[sharp(still) > 1.5])))
        v = dict(film=round(s[1] / s[0], 2), strong=round(s[2] / s[0], 2), without=round(s[0], 2)); f = path('motion blur', '.jpg'); m.sheet(im, f, 2, 1200, 1.0, ['off, moving', 'at rest', 'film, moving', 'at rest', 'strong, moving', 'at rest'])
        note('Motion blur', 'turn of 40 degrees a second', 'film keeps < 75 % of the fine detail, strong < 60 %', v['film'] < 0.75 and v['strong'] < 0.6, v, [f])

def upscalers():
    """DLSS, FSR, XeSS against the same picture without them: dots, stripes, gray walls; at rest and while the camera slides."""
    for view in ('tree', 'arcade'):
        base = settings(gi=3, giQuality=1, aa=3); do(base + ',' + pose(VIEWS[view])); wait(9); ref = shot()[0]; r2 = shot()[0]; own, calm = m.dots(r2, ref), m.unrest([ref, r2, shot()[0], shot()[0]], ref); ref.save(path(f'without upscaler {view}', '.png')); do('side=0.3'); wait(2.5); slide = shot()[0]; do('side=0'); wait(0.4)
        for up, un in ((1, 'DLSS'), (2, 'FSR'), (3, 'XeSS')):
            for q, qn in enumerate(('Native', 'Quality', 'Balanced', 'Performance')):
                name = f'{un} {qn}, {view}'
                if not wanted(name): continue
                do(base + f',upscaler={up},upscaleQuality={q},' + pose(VIEWS[view])); wait(5); im = [shot()[0] for _ in range(4)]; do('side=0.3'); wait(2.5); mov = shot()[0]; do('side=0'); wait(0.4); mov.save(path(name, '-moving.png'))
                b = [m.blocks(i) for i in im]; g = m.gray(b[-1], m.blocks(ref)); (rough, lean), (rough2, lean2) = m.stripes(im[-1], ref), m.stripes(mov, slide); grain = m.unrest(im, ref)
                v = dict(dots=m.dots(im[-1], ref), dots_without=own, rough=rough, rough_moving=rough2, diagonal=lean, diagonal_moving=lean2, flicker=grain, flicker_without=calm, **g)
                f = path(name, '.jpg'); cx, cy = ref.width // 2, ref.height // 2; crop = lambda i: i.crop((cx - 640, cy - 360, cx + 640, cy + 360)); m.sheet([crop(ref), crop(im[-1]), crop(mov)], f, 3, 1280, 1.0, ['without', name, 'moving']); im[-1].save(path(name, '.png'))
                note('Upscaler', name, 'on plain walls: dots < 300 per million, fine detail < 2x, diagonal < 0.25, flicker < 3 steps more; color > 0.85, lifted < 5 L*', v['dots'] < 300 + own and max(rough, rough2) < 2 and max(lean, lean2) < 0.25 and grain < 3 + calm and (v['chroma'] or 1) > 0.85 and v['lift'] < 5, v, [f])

def pace():
    """How even the GPU's work is from frame to frame (a zigzag in the frame graph), at rest and moving. Not in `all`: needs --fps 240 and
    a card nobody else uses."""
    token = os.path.join(os.path.dirname(EXE), 'Saved', 'remote-profiler.token')
    def ask(**k):
        r = urllib.request.Request(f'http://127.0.0.1:{A.port}/profiler', json.dumps(k).encode(), {'Authorization': 'Bearer ' + open(token).read().strip(), 'Content-Type': 'application/json'})
        return json.loads(web.open(r, timeout=600).read())
    if A.fps < 200: sys.exit('pace needs --fps 240')
    for view in ('arcade', 'door'):
        for gi, q in [(0, 0), (2, 2), (3, 0), (3, 1), (3, 2), (4, 2)]:
            for moves in (False, True):
                name = f"{called(gi, q)}, {view}, {'moving' if moves else 'at rest'}"
                if not wanted(name): continue
                do(settings(**HIGH, gi=gi, giQuality=q) + ',' + pose(VIEWS[view])); wait(10)
                if moves: do('turn=12'); wait(1)
                ask(command='start', maxFrames=2000); wait(6); c = ask(command='stop').get('capture') or {}; do('turn=0'); g, names = c.get('gpu') or [], c.get('names')
                top = [(names[g[i]], g[i + 3], g[i + 4]) for i in range(0, len(g), 5) if g[i + 2] == 0]  # name, begin and end in ns
                if len(top) < 60: note('Pace', name, 'a recording of the GPU', False, dict(rows=len(top))); continue
                mark = max({n for n, _, _ in top}, key=[n for n, _, _ in top].count); begins = sorted(a for n, a, _ in top if n == mark)[3:]
                t = np.histogram([a for _, a, _ in top], begins, weights=[(b - a) / 1e6 for _, a, b in top])[0]; middle = float(np.median(t)); u = t - t.mean()
                same = {k: float((u[k:] * u[:-k]).mean() / max(u.var(), 1e-9)) for k in range(2, 13)}; k = max(same, key=same.get)
                v = dict(gpu_ms=round(middle, 2), slowest_twentieth=round(float(np.percentile(t, 95)), 2), quickest_twentieth=round(float(np.percentile(t, 5)), 2), step=round(float(np.abs(np.diff(t)).mean()), 2),
                         repeats_every=k if same[k] > 0.4 else None, frames=len(t), row=[round(float(x), 1) for x in t[100:124]])
                note('Pace', name, 'the slowest twentieth of the frames within 15 % of the middle', v['slowest_twentieth'] < 1.15 * middle, v, control=not gi)

def fresh():
    """The first minutes after the game starts: the light of a dark place must not start far too bright (or dark) and creep to where it
    belongs. A start of the game for every case, for what an earlier case left behind hides this."""
    for view, ev in (('aisle', 7), ('door', 5)):
        for gi, q in [(3, 1), (2, 2), (4, 2), (3, 0), (3, 2)]:
            name = f'{called(gi, q)}, {view}'
            if not wanted(name): continue
            here = f',exposure.minEV={ev},exposure.maxEV={ev},' + pose(VIEWS[view])
            def anew_from(gi):
                global _log
                stop(); game.wait(30); time.sleep(2 * A.slow); _log = 0; start(); do(settings(**HIGH, gi=gi, giQuality=q) + here)
            # what never heals looks the same at the end, and even with the method switched off and on: so it is compared with a start of
            # the game that had only the sky's light until everything was loaded
            anew_from(0); wait(20); do(settings(**HIGH, gi=gi, giQuality=q) + here); wait(160); anew = shot()[0]
            anew_from(gi); t = time.time(); series = []
            for at in (5, 10, 20, 40, 80, 160): wait(at - (time.time() - t) / A.slow); series.append((at, shot()[0]))
            light = [m.smooth(m.blocks(i) @ m.W, 2) for _, i in series] + [m.smooth(m.blocks(anew) @ m.W, 2)]; good = (light[-1] > 0.002) & (light[-1] < 0.7); off = [np.log2(np.maximum(x, 5e-4) / np.maximum(light[-1], 5e-4))[good] for x in light[:-1]]
            v = {f'{at} s': [round(float(np.median(o)), 2), round(float(np.percentile(o, 5)), 2), round(float(np.percentile(o, 95)), 2)] for (at, _), o in zip(series, off)}
            v['creeps'] = round(v['160 s'][0] - v['40 s'][0], 2)
            d = m.lightness(m.smooth(m.blocks(series[-1][1]))) - m.lightness(m.smooth(m.blocks(anew))); v['stays_wrong'] = round(float((np.abs(d) > 8).mean() * 100), 2)
            f, g = path(name, '-start.jpg'), path(name, '-start-map.png'); m.sheet([i for _, i in series] + [anew], f, 2, 1200, labels=[f'{at} s' for at, _ in series] + ['a start with Sky only first']); m.heat(np.abs(d), g)
            note('After the start', name, 'light against a start with Sky only first, stops (middle, darkest and brightest twentieth): from 20 s on the middle within 0.3, the twentieths within 1; at the end less than 0.3 % of the picture off by 8 L*',
                 all(abs(x[0]) < 0.3 and x[1] > -1 and x[2] < 1 for k, x in v.items() if k not in ('5 s', '10 s', 'stays_wrong', 'creeps')) and v['stays_wrong'] < 0.3, v, [f, g])

SETS = dict(pace=pace, fresh=fresh, rest=rest, motion=motion, live=live, night=night, switches=switches, upscalers=upscalers, truth=truth)
start()
if A.places and A.sets in ('all', 'motion'): sys.exit('motion needs a demo with --pose-log')
for s in [k for k in SETS if k != 'pace'] if A.sets == 'all' else A.sets.split(','):
    SETS[s]()
if not A.places:
    log = poses(); step = np.diff(log[:, 0]); long = [(round((log[i, 0] - log[0, 0]) / 1000), round(float(step[i]) / 1000, 1)) for i in np.flatnonzero(step > 1500)]
    note('Stalls', 'the game stood still for more than 1.5 s (second, how long)', 'then the numbers of that time are doubtful', True, dict(stalls=long), control=True)
bad = [r for r in results if r['ok'] is False]; print('invalid:', [r['name'] for r in results if r.get('invalid')]); print(f"{len(bad)} of {sum(r['ok'] is not None for r in results)} checks FAIL", flush=True)

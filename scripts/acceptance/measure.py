"""What a person sees, in numbers: every measure takes finished pictures (8 bit sRGB) and works in L* (CIELAB lightness: about
1 is the smallest step seen side by side), on blocks of 16 x 16 pixels, and answers with the WORST place, never a median: on Kamil's
two pictures of the dark door a median says 0.1 while single patches jump by 25."""
import numpy as np
from PIL import Image

N = 16

def linear(im):
    x = np.arange(256) / 255.0
    lut = np.where(x < 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4).astype(np.float32)
    return lut[np.asarray(im)]

def blocks(im, n=N):
    """Mean linear color of every block, (rows, columns, 3)."""
    a = linear(im); h, w = a.shape[0] // n * n, a.shape[1] // n * n
    return a[:h, :w].reshape(h // n, n, w // n, n, 3).mean((1, 3))

W = np.array([0.2126, 0.7152, 0.0722], np.float32)

def lightness(rgb, gain=1.0):
    y = np.minimum((rgb @ W) * gain, 1)
    return np.where(y > 0.008856, 116 * np.cbrt(y) - 16, 903.3 * y)

def lab(rgb, gain=1.0):
    m = np.array([[0.4124, 0.3576, 0.1805], [0.2126, 0.7152, 0.0722], [0.0193, 0.1192, 0.9505]], np.float32)
    x = np.minimum(rgb * gain, 1) @ m.T / [0.9505, 1, 1.089]
    f = np.where(x > 0.008856, np.cbrt(np.maximum(x, 1e-9)), 7.787 * x + 16 / 116)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)

def smooth(a, r=1):
    """Mean over (2r+1)^2 blocks: a single noisy block is no spot."""
    p = np.pad(a, [(r, r), (r, r)] + [(0, 0)] * (a.ndim - 2), 'edge'); k = 2 * r + 1; s = 0
    for i in range(k):
        for j in range(k): s = s + p[i:i + a.shape[0], j:j + a.shape[1]]
    return s / k ** 2

def dilate(m, r=1):
    return smooth(m.astype(np.float32), r) > 1e-6

def components(mask):
    """Connected places of a mask: [(size, (row, column) of the middle, mask)], largest first."""
    left = mask.copy(); out = []
    while left.any():
        seed = np.zeros_like(left); seed[tuple(np.argwhere(left)[0])] = True
        while True:
            grown = dilate(seed) & left
            if (grown == seed).all(): break
            seed = grown
        left &= ~seed; at = np.argwhere(seed); out.append((int(seed.sum()), tuple(int(v) for v in at.mean(0)), seed))
    return sorted(out, key=lambda c: -c[0])

def spots(series, gain=1.0, still=None, step=3.0):
    """Spots that come and go while nothing moves. For every block, how far its color travels over the series (after smoothing over 3 x 3
    blocks, and without a change of the whole picture, which is the exposure's). still: the same from a run without the light under test;
    where that moves too (leaves in the wind), it is taken off. Returns the worst travel in L*, how much of the picture travels more than
    `step`, in how many separate places (near spots merge: go by the percentage), and the map."""
    labs = []
    for rgb in series:
        labs.append(smooth(lab(rgb, gain)))
    s = np.stack(labs); s[..., 0] -= np.median((s[..., 0] - s[0, ..., 0]).reshape(len(s), -1), 1)[:, None, None]
    d = s.max(0) - s.min(0); travel = np.sqrt(d[..., 0] ** 2 + (0.5 * d[..., 1]) ** 2 + (0.5 * d[..., 2]) ** 2)
    if still is not None: travel = np.maximum(travel - 1.5 * dilate_max(still), 0)
    c = components(travel > step); left = travel.copy(); at = []
    for _ in range(6):  # the worst places, not close to each other
        y, x = np.unravel_index(int(left.argmax()), left.shape)
        if left[y, x] <= step: break
        at.append((int(x) * N + N // 2, int(y) * N + N // 2)); left[max(0, y - 8):y + 9, max(0, x - 8):x + 9] = 0
    return dict(worst=round(float(travel.max()), 1), percent=round(float((travel > step).mean() * 100), 2), places=sum(1 for n, _, _ in c if n >= 2), at=at), travel

def dilate_max(a, r=1):
    p = np.pad(a, r, 'edge'); k = 2 * r + 1
    return np.max([p[i:i + a.shape[0], j:j + a.shape[1]] for i in range(k) for j in range(k)], 0)

def sheet(images, path, columns=4, width=640, bright=None, labels=None, marks=()):
    """The pictures side by side, brightened (gamma kept), to be looked at."""
    from PIL import ImageDraw
    if bright is None:  # by the first picture: its middle to a well visible gray, never darker than it is
        bright = min(8.0, max(1.0, 95.0 / max(float(np.median(np.asarray(images[0].resize((160, 90), Image.BOX)) @ W)), 1.0)))
    out = []
    for i, im in enumerate(images):
        t = im.resize((width, im.height * width // im.width), Image.BOX).point([min(255, int(v * bright)) for v in range(256)] * 3); d = ImageDraw.Draw(t)
        if labels: d.text((6, 6), str(labels[i]), fill=(255, 255, 0))
        for x, y in marks: s = width / im.width; d.ellipse([x * s - 14, y * s - 14, x * s + 14, y * s + 14], outline=(0, 255, 255))
        out.append(t)
    w, h = out[0].size; s = Image.new('RGB', (w * min(columns, len(out)), h * -(-len(out) // columns)))
    for i, t in enumerate(out): s.paste(t, (i % columns * w, i // columns * h))
    s.save(path, quality=92)

def heat(travel, path, top=12.0):
    """The map of a measure: black 0, red half, yellow `top` L* and more."""
    v = np.clip(travel / top, 0, 1); rgb = np.stack([np.clip(v * 2, 0, 1), np.clip(v * 2 - 1, 0, 1), 0 * v], -1)
    Image.fromarray((rgb * 255).astype(np.uint8)).resize((travel.shape[1] * 6, travel.shape[0] * 6), Image.NEAREST).save(path)

def align(im, settled, most=4):
    """Both pictures cut to what they share: they come from the same pose, so only a few pixels can lie between them (phase correlation of the edges); further would be a false match."""
    def edges(i):  # of both directions, on a log scale: the same in dark and burnt pictures, whatever the light does
        g = np.log(np.asarray(i, np.float32) @ W + 4); e = np.abs(np.diff(g, axis=1, append=g[:, -1:])) + np.abs(np.diff(g, axis=0, append=g[-1:])); return (e - e.mean()) * np.outer(np.hanning(e.shape[0]), np.hanning(e.shape[1]))
    a, b = edges(im), edges(settled); f = np.fft.rfft2(a) * np.conj(np.fft.rfft2(b))
    c = np.fft.irfft2(f / (np.abs(f) + 1e-2), a.shape); near = np.zeros_like(c, bool); near[:most, :most] = near[-most:, :most] = near[:most, -most:] = near[-most:, -most:] = True
    y, x = np.unravel_index(np.argmax(np.where(near, c, -1)), c.shape); h, w = a.shape; y, x = int(y - h if y > h // 2 else y), int(x - w if x > w // 2 else x)
    box = lambda y, x: (max(x, 0), max(y, 0), w + min(x, 0), h + min(y, 0))
    return im.crop(box(y, x)), settled.crop(box(-y, -x)), (x, y)

def moving(im, settled):
    """A picture taken in motion against the settled one from the same place, in L*: positive = brighter in motion. Whole picture, dark
    third of the settled picture, each side's outer tenth against the middle (the one furthest off), the worst places of about 5 x 5
    blocks, single blocks that stand out of their neighbourhood (leaves and cloth that flicker), and fine noise the settled picture has not."""
    a, b = blocks(im), blocks(settled); one = lightness(a) - lightness(b); a, b = lightness(smooth(a, 2)), lightness(smooth(b, 2)); d = a - b; h, w = d.shape; y, x = h // 10, w // 10
    dark = b <= np.percentile(b, 33); middle = float(d[y:-y, x:-x].mean()); sides = dict(left=d[:, :x], right=d[:, -x:], top=d[:y], bottom=d[-y:]); sides = {k: round(float(v.mean()) - middle, 1) for k, v in sides.items()}
    t, u = texture(im)[0], texture(settled)[0]
    return dict(whole=round(float(d.mean()), 1), dark=round(float(d[dark].mean()), 1), **sides, darkest=round(float(np.percentile(d, 1)), 1), brightest=round(float(np.percentile(d, 99)), 1),
                flicker=round(float(np.percentile(np.abs(one - smooth(one, 2)), 99)), 1), noise=round(float(np.percentile(t - dilate_max(u), 99)), 1)), d

def texture(im, n=64):
    """Fine detail of every 64 x 64 block: (its strength in 8 bit steps, how much it leans to one diagonal, -1..1). Kamil's picture with FSR
    has short dashes along one diagonal on the plain pillars; only the comparison with the picture without an upscaler tells them from stone."""
    g = np.asarray(im, np.float32) @ W; d = np.clip(g - sum(np.roll(g, (i, j), (0, 1)) for i in range(-2, 3) for j in range(-2, 3)) / 25, -20, 20)
    def c(dy, dx):
        q = d * np.roll(d, (-dy, -dx), (0, 1)); h, w = q.shape[0] // n, q.shape[1] // n
        return q[:h * n, :w * n].reshape(h, n, w, n).mean((1, 3))
    v = np.maximum(c(0, 0), 0.25)
    return np.sqrt(v), (c(1, 1) - c(1, -1)) / v

def stripes(im, without):
    """(how much stronger the fine detail got, how much further it leans to a diagonal): the worst twentieth, and the third worst, of the
    blocks that are plain without the upscaler."""
    (a, la), (b, lb) = texture(im), texture(without); at = plain(without)
    lean = np.sort(np.abs(la - lb)[at & (a > 1)])[::-1]  # (dashes may cover a hand's breadth of one pillar only: the third worst block)
    return round(float(np.percentile((np.maximum(a, 1.5) / np.maximum(b, 1.5))[at], 95)), 2), round(float(lean[2]), 2) if len(lean) > 20 else 0.0

def plain(without, n=64):
    """The blocks that are plain stone or cloth without the upscaler. In leaves an upscaler rightly draws more than TAA does."""
    t = texture(without, n)[0]; return t < min(np.percentile(t, 50), 6.0)

def dots(im, without, step=10):
    """Single bright or dark pixels on plain places, which the picture without the upscaler has not: per million pixels there."""
    def lone(i):
        g = np.asarray(i, np.float32) @ W; near = np.median(np.stack([np.roll(g, s, a) for a in (0, 1) for s in (-2, 2)]), 0); return np.abs(g - near)
    k, p = np.ones((64, 64), bool), plain(without); m = np.kron(p, k); h, w = m.shape; a, b = lone(im)[:h, :w], dilate_max(lone(without)[:h, :w], 1)
    return round(float(((a > step) & (b < step / 2) & m).sum() / max(m.sum(), 1) * 1e6), 1)

def unrest(images, without):
    """How much a pixel of a plain place changes from picture to picture at rest, 8 bit steps: the worst two hundredth."""
    g = np.stack([np.asarray(i, np.float32) @ W for i in images]).std(0); m = np.kron(plain(without), np.ones((64, 64), bool)); return round(float(np.percentile(g[:m.shape[0], :m.shape[1]][m], 99.5)), 1)

def gray(rgb, reference):
    """Washed out walls: color (chroma) and contrast of the picture against the reference, 1 = the same; the worst tenth of the places."""
    a, b = lab(smooth(rgb)), lab(smooth(reference)); ca, cb = np.hypot(a[..., 1], a[..., 2]), np.hypot(b[..., 1], b[..., 2]); m = (cb > 6) & (b[..., 0] > 8)
    return dict(chroma=round(float(np.percentile(ca[m] / cb[m], 10)), 2) if m.sum() > 50 else None, lift=round(float(np.percentile((a - b)[..., 0], 95)), 1))

def off(a, b):
    """How far the blocks of one picture are from another's: L* and half of a, b (what is over 1 to 2 is seen side by side)."""
    return ((lab(smooth(a)) - lab(smooth(b))) * [1, 0.5, 0.5]).astype(np.float32)

def follow(before, now, guess, way):
    """Where every block of the first picture is by now, in pixels (rows, columns, (y, x)): places are found again in the next settled picture
    piece by piece (phase correlation of 128 x 128 pixels), starting from `guess`, what the camera's turn moves them to the right."""
    h, w = now.height // N, now.width // N
    if way is None: return np.zeros((h, w, 2), np.float32)
    way = np.pad(way, ((0, max(h - len(way), 0)), (0, max(w - way.shape[1], 0)), (0, 0)), 'edge')[:h, :w]  # (align cuts a few pixels off)
    n, step, g = 128, 64, int(round(guess)); a, b = (np.log(np.asarray(i, np.float32) @ W + 4) for i in (before, now)); win = np.outer(np.hanning(n), np.hanning(n)); H, V = min(a.shape[0], b.shape[0]), min(a.shape[1], b.shape[1])
    ys, xs = range(0, H - n + 1, step), range(0, V - n + 1, step); move = np.zeros((len(ys), len(xs), 2), np.float32)
    for j, y in enumerate(ys):
        for i, x in enumerate(xs):
            to = min(max(x + g, 0), V - n); p, q = a[y:y + n, x:x + n], b[y:y + n, to:to + n]; p, q = (p - p.mean()) * win, (q - q.mean()) * win
            f = np.fft.rfft2(q) * np.conj(np.fft.rfft2(p)); c = np.fft.irfft2(f / (np.abs(f) + 0.05 * np.abs(f).max() + 1e-9), (n, n)); c = np.roll(c, (40, 40), (0, 1))[:81, :81]
            dy, dx = np.unravel_index(int(c.argmax()), c.shape); move[j, i] = (dy - 40, dx - 40 + to - x)
    p = np.pad(move, ((1, 1), (1, 1), (0, 0)), 'edge'); move = np.median(np.stack([p[1 + j:p.shape[0] - 1 + j, 1 + i:p.shape[1] - 1 + i] for j in (-1, 0, 1) for i in (-1, 0, 1)]), 0)  # (plain cloth finds nothing of its own: as its neighbours)
    at = np.stack(np.meshgrid(np.arange(h) * N + N / 2, np.arange(w) * N + N / 2, indexing='ij'), -1) + way; k = lambda v, m: np.clip(np.nan_to_num((v - n / 2) / step).round().astype(int), 0, m - 1)
    return way + move[k(at[..., 0], len(ys)), k(at[..., 1], len(xs))]

def carried(e, way):
    """The errors of a picture (blocks), read where the first picture's blocks are by now; what left the picture counts as nothing."""
    h, w = e.shape[:2]; y, x = np.meshgrid(np.arange(way.shape[0]), np.arange(way.shape[1]), indexing='ij'); y, x = y + way[..., 0] / N, x + way[..., 1] / N; gone = (y < 0) | (x < 0) | (y > h - 1) | (x > w - 1); y, x = np.clip(y, 0, h - 1.001), np.clip(x, 0, w - 1.001)
    i, j = y.astype(int), x.astype(int); u, v = (y - i)[..., None], (x - j)[..., None]; out = (e[i, j] * (1 - v) + e[i, j + 1] * v) * (1 - u) + (e[i + 1, j] * (1 - v) + e[i + 1, j + 1] * v) * u
    out[gone] = np.nan; return out

def blip(series):
    """The largest peak or dip in time of every block: how far its light goes AND comes back, L*. 0 for light that only rises or only falls."""
    up = np.maximum.accumulate; best = 0
    for s in (series, -series):
        rise, fall = s - -up(-s), s - -up(-s[::-1])[::-1]; best = np.maximum(best, np.minimum(rise, fall).max(0))
    return np.sqrt((best ** 2).sum(-1))

def live(motion, after, still=None):
    """motion: per stretch of consecutive frames their errors (frames, rows, columns, 3) against the settled pictures of the same places;
    after: the same for the frames since the camera stopped (60 a second); still: the maps of the run without GI, whose own flicker (leaves, edges) is taken off."""
    size = lambda a: np.sqrt((a ** 2).sum(-1)); rows, columns = after.shape[1:3]
    def fit(a): b = np.zeros((rows, columns), np.float32); a = np.nan_to_num(a)[:rows, :columns]; b[:a.shape[0], :a.shape[1]] = a; return b
    maps = dict(motion=np.max([fit(blip(w)) for w in motion], 0), off=np.max([fit(size(w).max(0)) for w in motion], 0), after=blip(after[:60]).astype(np.float32), late=size(after[-1]))
    clean = {k: a if still is None else np.maximum(a - 1.5 * dilate_max(still[k]), 0) for k, a in maps.items()}
    wrong = np.array([(np.maximum(size(e) - (0 if still is None else 1.5 * dilate_max(still['late'])), 0) > 3).mean() * 100 for e in after]); bad = np.flatnonzero(wrong > 0.5)
    where = lambda a: tuple(int(v) * N + N // 2 for v in np.unravel_index(int(np.nan_to_num(a).argmax()), a.shape))[::-1]; p = lambda a, step: round(float((a > step).mean() * 100), 2)
    return dict(jumps=p(clean['motion'], 3), jumps_worst=round(float(clean['motion'].max()), 1), off=p(clean['off'], 6), off_worst=round(float(clean['off'].max()), 1), jumps_after=p(clean['after'], 3), after_worst=round(float(clean['after'].max()), 1),
                settles=round((int(bad[-1]) + 1) / 60, 2) if len(bad) else 0.0, wrong_at_stop=round(float(wrong[0]), 2), at_motion=where(clean['motion']), at_after=where(clean['after'])), maps if still is None else clean

def strip(frames, at, path, size=320, zoom=2):
    """The same place in consecutive frames, brightened, enough to see it jump."""
    x, y = min(max(at[0] - size // 2, 0), frames[0].width - size), min(max(at[1] - size // 2, 0), frames[0].height - size)
    sheet([f.crop((x, y, x + size, y + size)).resize((size * zoom, size * zoom), Image.BICUBIC) for f in frames], path, 4, size * zoom, labels=[str(i) for i in range(len(frames))])

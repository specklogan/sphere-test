#!/usr/bin/env python3
"""Generates every block texture at 64x64 into textures/blocks64/ (deterministic; ground textures tile seamlessly).

Most materials keep the colours of their 16x16 version in textures/blocks/: a new 64x64 structure field (noise,
grains, bedding, bark, rings...) is drawn, then histogram-matched to the old texture's pixels, so each texel takes
the old colour at the same brightness rank. The palette, mean colour and biome tint calibration stay the same, and
only the detail changes. Plants, flowers, the torch, planks and water are drawn directly.

Conventions the engine expects (see src/BlockTextures.h):
  - grass_block_top, leaves and grassy plants are grey (tinted per biome at runtime).
  - grass_block_side's overhang is grey * #91BD59, which the loader turns back into a tint mask.
  - cut-out textures (plants, leaves) use alpha 0 / 255.
  - torch.png: the stick is columns 28-35, rows 24-63 (the 16-grid model's 7-8 x 6-15, times 4); the flame (rows
    24-31) is bright orange/yellow (r > 230, g > 140, the emissive mask), and nothing else is.

    python3 tools/gen_textures_64.py
"""
import math
import os
import random

from PIL import Image

S = 64
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "textures")
OLD = os.path.join(ROOT, "blocks")
OUT = os.path.join(ROOT, "blocks64")


# --- basics -----------------------------------------------------------------------------------------------------

def clamp(v, lo=0, hi=255):
    return max(lo, min(hi, int(round(v))))


def lum(c):
    return 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]


def mixc(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def shade(c, f):
    return tuple(v * f for v in c[:3])


def grid(v=0.0):
    return [[v for _ in range(S)] for _ in range(S)]


def save(name, px):
    """px[y][x]: (r, g, b) opaque, (r, g, b, a), or None (transparent)."""
    img = Image.new("RGBA", (S, S))
    for y in range(S):
        for x in range(S):
            c = px[y][x]
            if c is None:
                img.putpixel((x, y), (0, 0, 0, 0))
            else:
                a = c[3] if len(c) > 3 else 255
                img.putpixel((x, y), (clamp(c[0]), clamp(c[1]), clamp(c[2]), clamp(a)))
    img.save(os.path.join(OUT, name + ".png"))


def load_old(name):
    img = Image.open(os.path.join(OLD, name + ".png")).convert("RGBA")
    w, h = img.size
    return [[img.getpixel((x, y)) for x in range(w)] for y in range(h)]


def old_pixels(name, pred=None):
    """The old texture's opaque pixels (rgb), optionally filtered."""
    out = []
    for row in load_old(name):
        for p in row:
            if p[3] >= 128 and (pred is None or pred(p)):
                out.append(p[:3])
    return out


# --- noise ------------------------------------------------------------------------------------------------------

def vnoise(seed, cx, cy=None):
    """Tiling value noise in [0, 1] with cx x cy lattice cells over the texture (smoothstep interpolation)."""
    cy = cy or cx
    rnd = random.Random(seed)
    g = [[rnd.random() for _ in range(cx)] for _ in range(cy)]
    out = grid()
    for y in range(S):
        fy = (y + 0.5) * cy / S
        y0 = int(fy)
        ty = fy - y0
        ty = ty * ty * (3 - 2 * ty)
        y0 %= cy
        y1 = (y0 + 1) % cy
        for x in range(S):
            fx = (x + 0.5) * cx / S
            x0 = int(fx)
            tx = fx - x0
            tx = tx * tx * (3 - 2 * tx)
            x0 %= cx
            x1 = (x0 + 1) % cx
            a = g[y0][x0] + (g[y0][x1] - g[y0][x0]) * tx
            b = g[y1][x0] + (g[y1][x1] - g[y1][x0]) * tx
            out[y][x] = a + (b - a) * ty
    return out


def fbm(seed, cells=4, octaves=4, gain=0.55, aspect=1.0):
    """Sum of octaves of vnoise; aspect scales the vertical cell count (< 1 stretches features vertically)."""
    out = grid()
    amp, total = 1.0, 0.0
    for o in range(octaves):
        c = cells * (2 ** o)
        if c > S:
            break
        n = vnoise(seed * 31 + o, c, max(1, int(round(c * aspect))))
        for y in range(S):
            for x in range(S):
                out[y][x] += n[y][x] * amp
        total += amp
        amp *= gain
    return [[v / total for v in row] for row in out]


def white(seed):
    rnd = random.Random(seed)
    return [[rnd.random() for _ in range(S)] for _ in range(S)]


def combine(*terms):
    """Weighted sum of (weight, field) pairs."""
    out = grid()
    for w, f in terms:
        for y in range(S):
            for x in range(S):
                out[y][x] += w * f[y][x]
    return out


def worley(seed, n):
    """Tiling cellular noise: per pixel (F1, F2, cell index), distances in pixels."""
    rnd = random.Random(seed)
    pts = [(rnd.random() * S, rnd.random() * S) for _ in range(n)]
    out = [[None] * S for _ in range(S)]
    for y in range(S):
        for x in range(S):
            px, py = x + 0.5, y + 0.5
            best = [(1e9, -1), (1e9, -1)]
            for i, (qx, qy) in enumerate(pts):
                dx = abs(px - qx)
                dy = abs(py - qy)
                dx = min(dx, S - dx)
                dy = min(dy, S - dy)
                d = dx * dx + dy * dy
                if d < best[0][0]:
                    best = [(d, i), best[0]]
                elif d < best[1][0]:
                    best[1] = (d, i)
            out[y][x] = (math.sqrt(best[0][0]), math.sqrt(best[1][0]), best[0][1])
    return out


def hist_match(field, palette, mask=None):
    """Colours each pixel from palette (a list of rgb, any length) by brightness rank: the pixel at rank r of the
    field takes the palette colour at the same quantile. mask: only those pixels (others None)."""
    pal = sorted(palette, key=lum)
    cells = [(field[y][x], y, x) for y in range(S) for x in range(S) if mask is None or mask[y][x]]
    cells.sort()
    out = [[None] * S for _ in range(S)]
    n = len(cells)
    for r, (_, y, x) in enumerate(cells):
        out[y][x] = pal[min(len(pal) - 1, int((r + 0.5) / n * len(pal)))]
    return out


def match_old(field, name, mask=None, pred=None):
    return hist_match(field, old_pixels(name, pred), mask)


# --- sprite drawing ---------------------------------------------------------------------------------------------

def canvas():
    return [[None] * S for _ in range(S)]


def put(c, x, y, col, wrap=False):
    if wrap:
        x %= S
        y %= S
    if 0 <= x < S and 0 <= y < S:
        c[y][x] = col


def disc(c, cx, cy, r, col, wrap=False):
    if r < 0.6:
        put(c, int(math.floor(cx)), int(math.floor(cy)), col, wrap)
        return
    for y in range(int(math.floor(cy - r)), int(math.ceil(cy + r)) + 1):
        for x in range(int(math.floor(cx - r)), int(math.ceil(cx + r)) + 1):
            if (x + 0.5 - cx) ** 2 + (y + 0.5 - cy) ** 2 <= r * r:
                put(c, x, y, col(x, y) if callable(col) else col, wrap)


def bezier(p0, p1, p2, t):
    a = (1 - t) * (1 - t)
    b = 2 * (1 - t) * t
    d = t * t
    return (a * p0[0] + b * p1[0] + d * p2[0], a * p0[1] + b * p1[1] + d * p2[1])


def stroke(c, p0, p1, p2, r0, r1, col, wrap=False):
    """A tapered curve (quadratic bezier p0 -> p2 via p1), radius r0 -> r1; col: rgb or f(t) -> rgb."""
    length = math.dist(p0, p1) + math.dist(p1, p2)
    steps = max(2, int(length * 3))
    for i in range(steps + 1):
        t = i / steps
        x, y = bezier(p0, p1, p2, t)
        disc(c, x, y, r0 + (r1 - r0) * t, col(t) if callable(col) else col, wrap)


def edge_shade(c, light=1.12, dark=0.78):
    """Pixel-art bevel on a sprite: texels with open space to the right / below darken, to the left / above lighten."""
    out = [row[:] for row in c]
    for y in range(S):
        for x in range(S):
            p = c[y][x]
            if p is None:
                continue
            right = x + 1 >= S or c[y][x + 1] is None
            below = y + 1 >= S or c[y + 1][x] is None
            left = x == 0 or c[y][x - 1] is None
            above = y == 0 or c[y - 1][x] is None
            if right or below:
                out[y][x] = shade(p, dark) + tuple(p[3:])
            elif left or above:
                out[y][x] = shade(p, light) + tuple(p[3:])
    return out


def gray(v):
    return (v, v, v)


# --- ground -----------------------------------------------------------------------------------------------------

def stone_field(seed):
    f = combine((1.0, fbm(seed, 4, 4)), (0.9, fbm(seed + 5, 16, 2)), (0.45, white(seed + 9)))
    # Dark seams: thin wandering cracks where a ridge noise is near its middle.
    ridge = fbm(seed + 11, 4, 3)
    for y in range(S):
        for x in range(S):
            if abs(ridge[y][x] - 0.5) < 0.012:
                f[y][x] -= 0.6
    return f


def stone():
    return match_old(stone_field(1), "stone")


def dirt(seed=10, name="dirt"):
    f = combine((1.0, fbm(seed, 8, 3)), (0.7, white(seed + 1)))
    rnd = random.Random(seed + 2)
    for _ in range(26):  # small stones and clods
        x, y = rnd.randrange(S), rnd.randrange(S)
        v = rnd.choice([-0.9, 0.9])
        r = rnd.choice([0.7, 1.2, 1.6])
        for yy in range(y - 2, y + 3):
            for xx in range(x - 2, x + 3):
                if (xx - x) ** 2 + (yy - y) ** 2 <= r * r:
                    f[yy % S][xx % S] += v
    return match_old(f, name)


def grass_field(seed):
    f = combine((1.0, fbm(seed, 8, 3)), (0.6, white(seed + 1)))
    rnd = random.Random(seed + 2)
    for _ in range(160):  # blade tips seen from above: short strokes
        x, y = rnd.randrange(S), rnd.randrange(S)
        v = rnd.choice([-0.5, 0.6])
        dx = rnd.choice([-1, 0, 1])
        for k in range(rnd.randint(2, 4)):
            f[(y + k) % S][(x + (dx if k > 1 else 0)) % S] += v
    return f


def grass_top():
    return match_old(grass_field(20), "grass_block_top")


def overhang(seed, base, top, depth, drip):
    """base with top (a texture) laid over its upper rows, jagged, with drips; a dark lip under the overhang."""
    rnd = random.Random(seed)
    n = vnoise(seed, 8, 1)
    out = [row[:] for row in base]
    for x in range(S):
        d = depth + int(n[0][x] * 5)
        if rnd.random() < 0.18:
            d += rnd.randint(3, 9)
        for y in range(d):
            out[y][x] = top[y][x]
        if d < S:
            out[d][x] = shade(base[d][x], 0.72)
    # Make the drips' ends rounded: carve isolated single columns down a little shorter.
    return out


def grass_side():
    ref = (145, 189, 89)
    g = grass_field(21)
    gp = hist_match(g, old_pixels("grass_block_top"))
    top = [[tuple(ref[i] * gp[y][x][0] / 255.0 * (1.0 if y < 8 else 0.92) for i in range(3)) for x in range(S)]
           for y in range(S)]
    return overhang(22, dirt(23), top, 10, 8)


def sand(name, seed):
    f = combine((1.0, fbm(seed, 8, 3)), (1.1, white(seed + 1)))
    return match_old(f, name)


def gravel():
    w = worley(40, 70)
    rnd = random.Random(41)
    tone = [rnd.random() for _ in range(70)]
    f = grid()
    for y in range(S):
        for x in range(S):
            f1, f2, i = w[y][x]
            edge = f2 - f1
            v = tone[i] * 0.8 + 0.2
            v += 0.25 * (1.0 - min(f1 / 5.0, 1.0))  # rounded: lighter towards each pebble's middle
            if edge < 1.0:
                v -= 0.9
            f[y][x] = v + 0.08 * rnd.random()
    return match_old(f, "gravel")


def smooth(name, seed, grain=0.5, cells=4):
    return match_old(combine((1.0, fbm(seed, cells, 4)), (grain, white(seed + 1))), name)


def podzol_top_px():
    f = combine((1.0, fbm(60, 8, 3)), (0.5, white(61)))
    rnd = random.Random(62)
    for _ in range(90):  # needles and leaf bits
        x, y = rnd.uniform(0, S), rnd.uniform(0, S)
        a = rnd.uniform(0, math.pi)
        ln = rnd.uniform(3, 7)
        v = rnd.choice([-1.2, 1.2, 1.2])
        for k in range(int(ln * 2)):
            t = k / 2.0
            f[int(y + math.sin(a) * t) % S][int(x + math.cos(a) * t) % S] = v + rnd.random() * 0.1
    return match_old(f, "podzol_top")


def podzol_side():
    return overhang(63, dirt(64), podzol_top_px(), 9, 4)


def coarse_dirt():
    w = worley(70, 40)
    rnd = random.Random(71)
    f = combine((1.0, fbm(72, 8, 3)), (0.6, white(73)))
    for y in range(S):
        for x in range(S):
            f1, f2, i = w[y][x]
            if f1 < 2.2 and i % 3 == 0:  # gravel bits
                f[y][x] += 0.9 if f1 < 1.2 else -0.6
    return match_old(f, "coarse_dirt")


def snowy_grass_side():
    snow = sand("powder_snow", 80)
    return overhang(81, dirt(82), snow, 12, 6)


def ice(name, seed, cracks):
    f = combine((1.0, fbm(seed, 4, 3)), (0.15, white(seed + 1)))
    rnd = random.Random(seed + 2)
    for _ in range(5):  # diagonal glints
        x0 = rnd.randrange(S)
        w = rnd.randint(1, 3)
        ln = rnd.randint(8, 22)
        y0 = rnd.randrange(S)
        for k in range(ln):
            for j in range(w):
                f[(y0 + k) % S][(x0 - k + j) % S] += 0.6
    for _ in range(cracks):  # white cracks
        x, y = rnd.uniform(0, S), rnd.uniform(0, S)
        a = rnd.uniform(0, 2 * math.pi)
        for k in range(rnd.randint(10, 26)):
            a += rnd.uniform(-0.5, 0.5)
            x += math.cos(a)
            y += math.sin(a)
            f[int(y) % S][int(x) % S] += 0.9
    return match_old(f, name)


# --- rock -------------------------------------------------------------------------------------------------------

def sandstone():
    n = fbm(90, 4, 2)
    f = grid()
    rnd = random.Random(91)
    w = white(92)
    for y in range(S):
        for x in range(S):
            yy = y + n[y][x] * 6
            f[y][x] = 0.5 + 0.35 * math.sin(yy / S * 2 * math.pi * 6) + 0.25 * w[y][x] + 0.2 * fbm_cache(93)[y][x]
    return match_old(f, "sandstone")


_FBM = {}


def fbm_cache(seed, cells=8, octaves=3):
    k = (seed, cells, octaves)
    if k not in _FBM:
        _FBM[k] = fbm(seed, cells, octaves)
    return _FBM[k]


def limestone():
    f = combine((1.0, fbm(100, 4, 4)), (0.35, white(101)))
    rnd = random.Random(102)
    for _ in range(9):  # fossil shells: small spirals and arcs
        cx, cy = rnd.uniform(0, S), rnd.uniform(0, S)
        r = rnd.uniform(2.0, 4.0)
        turns = rnd.uniform(1.0, 1.8)
        steps = int(r * 14)
        for k in range(steps):
            t = k / steps
            a = t * turns * 2 * math.pi
            rr = r * (0.25 + 0.75 * t)
            f[int(cy + math.sin(a) * rr) % S][int(cx + math.cos(a) * rr) % S] = -1.0
    return match_old(f, "limestone")


def shale():
    warp = fbm(110, 4, 2)
    w = white(111)
    f = grid()
    for y in range(S):
        for x in range(S):
            yy = y + warp[y][x] * 5
            f[y][x] = 0.5 + 0.3 * math.sin(yy / S * 2 * math.pi * 14) + 0.25 * vn_line(112, yy) + 0.2 * w[y][x]
    return match_old(f, "shale")


_LINES = {}


def vn_line(seed, y):
    if seed not in _LINES:
        rnd = random.Random(seed)
        _LINES[seed] = [rnd.random() for _ in range(S)]
    t = _LINES[seed]
    i = int(math.floor(y)) % S
    return t[i]


def conglomerate():
    base = old_pixels("conglomerate")
    matrix = match_old(combine((1.0, fbm(120, 8, 3)), (0.9, white(121))), "conglomerate")
    w = worley(122, 22)
    rnd = random.Random(123)
    pebbles = [(120, 116, 112), (190, 178, 160), (140, 100, 80), (96, 96, 104), (176, 150, 120)]
    col = [rnd.choice(pebbles) for _ in range(22)]
    size = [rnd.uniform(3.0, 6.0) for _ in range(22)]
    out = [row[:] for row in matrix]
    for y in range(S):
        for x in range(S):
            f1, f2, i = w[y][x]
            if f1 < size[i]:
                k = 1.0 + 0.18 * (1.0 - f1 / size[i])
                if f1 > size[i] - 1.0:
                    k = 0.75
                out[y][x] = shade(col[i], k * (0.94 + rnd.random() * 0.1))
    return out


def slate():
    warp = fbm(130, 4, 2)
    w = white(131)
    f = grid()
    for y in range(S):
        for x in range(S):
            d = (x + y * 0.5) + warp[y][x] * 8  # cleavage, slanted
            f[y][x] = 0.5 + 0.3 * math.sin(d / S * 2 * math.pi * 7) + 0.35 * w[y][x]
            if math.sin(d / S * 2 * math.pi * 7) > 0.97:
                f[y][x] -= 0.6
    return match_old(f, "slate")


def marble():
    warp = fbm(140, 4, 4)
    w = white(141)
    f = grid()
    for y in range(S):
        for x in range(S):
            v = math.sin((x + y + warp[y][x] * 70) / S * 2 * math.pi * 2)
            f[y][x] = 0.6 + 0.12 * w[y][x] - (0.9 if abs(v) < 0.08 else 0.25 if abs(v) < 0.2 else 0.0)
    return match_old(f, "marble")


def grains(name, seed, n, specks=0.0):
    w = worley(seed, n)
    rnd = random.Random(seed + 1)
    tone = [rnd.random() for _ in range(n)]
    wn = white(seed + 2)
    f = grid()
    for y in range(S):
        for x in range(S):
            f1, f2, i = w[y][x]
            f[y][x] = tone[i] + 0.25 * wn[y][x] - (0.2 if f2 - f1 < 0.8 else 0.0)
            if specks and wn[y][x] < specks:
                f[y][x] = -1.0
    return match_old(f, name)


def basalt():
    f = combine((1.0, fbm(160, 8, 3)), (1.0, white(161)))
    for y in range(S):  # faint columnar joints
        for x in (5, 26, 47):
            f[y][(x + (y // 21) * 3) % S] -= 0.5
    return match_old(f, "basalt")


def ore(name, seed, clumps):
    base = match_old(stone_field(1), "stone")  # the same stone as stone.png
    stone_cols = set(old_pixels("stone"))
    ore_cols = sorted(set(old_pixels(name, lambda p: p[:3] not in stone_cols)), key=lum)
    if len(ore_cols) < 2:
        ore_cols = sorted(set(old_pixels(name)), key=lum)[-4:]
    rnd = random.Random(seed)
    out = [row[:] for row in base]
    for _ in range(clumps):
        cx, cy = rnd.randrange(S), rnd.randrange(S)
        cells = set()
        for _ in range(rnd.randint(3, 6)):  # a clump of 3-6 nuggets
            nx, ny = cx + rnd.randint(-6, 6), cy + rnd.randint(-6, 6)
            r = rnd.uniform(1.6, 3.2)
            for y in range(int(ny - r) - 1, int(ny + r) + 2):
                for x in range(int(nx - r) - 1, int(nx + r) + 2):
                    if (x + 0.5 - nx) ** 2 + (y + 0.5 - ny) ** 2 <= r * r:
                        cells.add((x % S, y % S, (x - nx) + (y - ny), r))
        occupied = {(x, y) for x, y, _, _ in cells}
        for x, y, d, r in cells:
            t = max(0.0, min(1.0, 0.5 - d / (2.5 * r)))  # lit towards the top-left
            col = ore_cols[min(len(ore_cols) - 1, int(t * len(ore_cols)))]
            out[y][x] = col
        for x, y in occupied:  # dark rim below/right
            for dx, dy in ((1, 0), (0, 1)):
                q = ((x + dx) % S, (y + dy) % S)
                if q not in occupied:
                    out[q[1]][q[0]] = shade(out[q[1]][q[0]], 0.7)
    return out


def lava():
    warp = fbm(170, 4, 3)
    f2 = fbm(171, 4, 4)
    f = grid()
    for y in range(S):
        for x in range(S):
            wx = warp[y][x] * 30
            f[y][x] = f2[int(y + wx) % S][int(x + wx * 0.6) % S] + 0.1 * math.sin((x + wx) * 0.3)
    return match_old(f, "lava")


# --- wood and plants' blocks --------------------------------------------------------------------------------------

def bark_field(seed, fissure=0.09):
    f = combine((1.0, fbm(seed, 8, 3, aspect=0.25)), (0.35, white(seed + 1)))
    ridge = fbm(seed + 2, 6, 2, aspect=0.25)
    for y in range(S):
        for x in range(S):
            if abs(ridge[y][x] - 0.5) < fissure:
                f[y][x] -= 0.55
    return f


def log_side(name, seed):
    return match_old(bark_field(seed), name)


def birch_side():
    f = combine((1.0, fbm(180, 8, 2, aspect=0.5)), (0.3, white(181)))
    rnd = random.Random(182)
    for _ in range(16):  # black lenticels: horizontal dashes
        x, y = rnd.randrange(S), rnd.randrange(S)
        ln, h = rnd.randint(4, 14), rnd.randint(1, 3)
        for k in range(ln):
            for j in range(h if 2 < k < ln - 2 else 1):
                f[(y + j) % S][(x + k) % S] = -1.5
    return match_old(f, "birch_log")


def log_top(name, side_name, seed):
    """Concentric rings on a rounded square, inside a bark rim 4 texels wide."""
    warp = fbm(seed, 4, 2)
    w = white(seed + 1)
    f = grid()
    inner = [[False] * S for _ in range(S)]
    for y in range(S):
        for x in range(S):
            dx, dy = abs(x + 0.5 - S / 2), abs(y + 0.5 - S / 2)
            m = max(dx, dy)
            if m < S / 2 - 4:
                inner[y][x] = True
                r = (dx ** 4 + dy ** 4) ** 0.25 + warp[y][x] * 3
                f[y][x] = 0.5 + 0.4 * math.cos(r * 2 * math.pi / 6.5) + 0.15 * w[y][x]
    # Interior colours from the old top's middle (its rings), the rim from the bark.
    old = load_old(name)
    n = len(old)
    pal = [old[y][x][:3] for y in range(2, n - 2) for x in range(2, n - 2)]
    rings = hist_match(f, pal, inner)
    bark = hist_match(bark_field(seed + 3), old_pixels(side_name))
    out = [[rings[y][x] if inner[y][x] else bark[y][x] for x in range(S)] for y in range(S)]
    for y in range(S):  # a dark ring just inside the bark
        for x in range(S):
            m = max(abs(x + 0.5 - S / 2), abs(y + 0.5 - S / 2))
            if S / 2 - 5 <= m < S / 2 - 4:
                out[y][x] = shade(out[y][x], 0.72)
    return out


def leaves(name, seed, density=110, size=(2.4, 4.2)):
    """Grey (tinted) leaves: a dense mat of small pointed leaves, each lit on its upper left and outlined darker,
    with small holes punched through; tiles."""
    rnd = random.Random(seed)
    f = grid(-1.0)
    for _ in range(density * 5):
        x, y = rnd.uniform(0, S), rnd.uniform(0, S)
        r = rnd.uniform(*size)
        v = rnd.uniform(0.35, 0.65)
        a = rnd.uniform(0, math.pi)
        ca, sa = math.cos(a), math.sin(a)
        for yy in range(int(y - r) - 1, int(y + r) + 2):
            for xx in range(int(x - r) - 1, int(x + r) + 2):
                dx, dy = xx + 0.5 - x, yy + 0.5 - y
                u = dx * ca + dy * sa
                w2 = -dx * sa + dy * ca
                # pointed leaf: the half width shrinks towards both tips
                half = r * 0.5 * (1.0 - (u / r) ** 2)
                if abs(u) <= r and abs(w2) <= half:
                    edge = abs(w2) / max(half, 0.3)
                    val = v + 0.35 * (0.5 - (dx + dy) / (4 * r))
                    if edge > 0.7 or abs(u) > r * 0.8:
                        val -= 0.35
                    elif abs(w2) < 0.5 and abs(u) < r * 0.7:
                        val -= 0.12  # midrib
                    f[yy % S][xx % S] = val
    mask = [[f[y][x] > -1.0 for x in range(S)] for y in range(S)]
    for _ in range(density // 8):  # gaps
        hx, hy = rnd.uniform(0, S), rnd.uniform(0, S)
        hr = rnd.uniform(1.0, 2.4)
        for yy in range(int(hy - hr) - 1, int(hy + hr) + 2):
            for xx in range(int(hx - hr) - 1, int(hx + hr) + 2):
                if (xx + 0.5 - hx) ** 2 + (yy + 0.5 - hy) ** 2 <= hr * hr:
                    mask[yy % S][xx % S] = False
    return hist_match(f, old_pixels(name), mask)


def cactus_side():
    w = white(190)
    n = fbm(191, 4, 2, aspect=0.5)
    f = grid()
    ribs = (4, 20, 36, 52)
    for y in range(S):
        for x in range(S):
            d = min(min(abs(x - r), S - abs(x - r)) for r in ribs)
            f[y][x] = 0.55 + 0.35 * math.cos(d / 8 * math.pi) + 0.15 * w[y][x] + 0.2 * n[y][x]
    out = match_old(f, "cactus_side")
    lightest = max(old_pixels("cactus_side"), key=lum)
    rnd = random.Random(192)
    for r in ribs:  # spines on the ribs
        for y in range(rnd.randrange(6), S, 9):
            out[y][(r + 1) % S] = (226, 226, 196)
            out[y][(r + 2) % S] = (160, 160, 130)
    return out


def cactus_top():
    w = white(195)
    f = grid()
    for y in range(S):
        for x in range(S):
            dx, dy = abs(x + 0.5 - S / 2), abs(y + 0.5 - S / 2)
            r = (dx ** 3 + dy ** 3) ** (1 / 3)
            f[y][x] = 0.5 + 0.35 * math.cos(r * 2 * math.pi / 10) + 0.15 * w[y][x] - (0.4 if r > 28 else 0.0)
    return match_old(f, "cactus_top")


def planks():
    """Oak planks: four boards, end seams staggered, grain along the board."""
    pal = [(98, 70, 40), (126, 92, 54), (150, 112, 66), (170, 130, 80), (186, 146, 92), (204, 164, 108)]
    grain = fbm(200, 4, 4, aspect=8.0)  # long along x
    w = white(201)
    f = grid()
    for y in range(S):
        for x in range(S):
            f[y][x] = grain[y][x] * 1.0 + 0.25 * w[y][x]
    out = hist_match(f, [pal[i] for i in (0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 5)])
    seams = {0: 40, 1: 12, 2: 56, 3: 28}
    for b in range(4):
        y0 = b * 16
        for x in range(S):
            out[y0 + 15][x] = pal[0]  # gap under each board
            out[y0][x] = shade(out[y0][x], 1.08)  # lit top edge
        sx = seams[b]
        for y in range(y0, y0 + 15):
            out[y][sx] = pal[0]
            out[y][(sx + 1) % S] = shade(out[y][(sx + 1) % S], 1.1)
    return out


def water():
    """Only the inventory icon uses this (water itself is drawn by the water shader)."""
    pal = [(28, 62, 140), (38, 80, 168), (48, 92, 180), (60, 108, 196), (80, 130, 210), (120, 168, 228)]
    warp = fbm(210, 4, 2)
    f = grid()
    for y in range(S):
        for x in range(S):
            yy = y + warp[y][x] * 10
            f[y][x] = 0.5 + 0.35 * math.sin((yy + math.sin(x / S * 2 * math.pi * 2) * 4) / S * 2 * math.pi * 6) + \
                0.2 * warp[y][x]
    return hist_match(f, [pal[i] for i in (0, 1, 1, 2, 2, 2, 2, 3, 3, 4, 5)])


def torch():
    c = canvas()
    wood = [(74, 52, 28), (102, 72, 40), (130, 96, 56), (150, 114, 66)]
    for y in range(32, 64):
        for x in range(28, 36):
            k = x - 28
            col = wood[1] if k in (0, 7) else wood[2] if k in (1, 2) else wood[3] if k in (3, 4) else wood[2]
            if (y * 7 + k * 3) % 11 == 0:
                col = wood[0] if k in (0, 7) else wood[1]
            if y < 35:  # charred just under the flame
                col = shade(col, 0.6 if y < 33 else 0.8)
            c[y][x] = col
    for y in range(24, 32):
        for x in range(28, 36):
            dx, dy = abs(x + 0.5 - 32), abs(y + 0.5 - 28.5)
            if dx < 1.5 and dy < 2:
                col = (255, 250, 210)
            elif dx < 2.5 and dy < 3:
                col = (255, 226, 120)
            else:
                col = (250, 162, 40)
            c[y][x] = col
    return c


# --- plants -----------------------------------------------------------------------------------------------------

def blade_set(seed, n, hmin, hmax, base_y, tones, rmax=1.6, spread=(6, 58), lean=10, out=None):
    rnd = random.Random(seed)
    c = out or canvas()
    for _ in range(n):
        bx = rnd.uniform(*spread)
        h = rnd.uniform(hmin, hmax)
        tx = bx + rnd.uniform(-lean, lean)
        ctrl = (bx + (tx - bx) * 0.2, base_y - h * 0.6)
        tone = rnd.choice(tones)
        stroke(c, (bx, base_y + 1), ctrl, (tx, base_y - h), rmax, 0.4,
               lambda t, tone=tone: shade(tone, 0.82 + 0.3 * t))
    return c


def short_grass():
    c = blade_set(300, 16, 16, 44, 63, [gray(150), gray(170), gray(190), gray(205)])
    return tint_match(edge_shade(c), "short_grass")


def tint_match(c, name):
    """Recolour a grey sprite with the old texture's opaque colours by brightness rank."""
    mask = [[c[y][x] is not None for x in range(S)] for y in range(S)]
    f = [[lum(c[y][x]) if c[y][x] is not None else 0 for x in range(S)] for y in range(S)]
    return hist_match(f, old_pixels(name), mask)


def fern():
    rnd = random.Random(310)
    c = canvas()
    for frond in range(5):
        bx = 32 + rnd.uniform(-4, 4)
        ang = -math.pi / 2 + (frond - 2) * 0.42 + rnd.uniform(-0.1, 0.1)
        ln = rnd.uniform(34, 50) * (1.0 if frond in (1, 2, 3) else 0.75)
        tone = gray(rnd.choice([140, 160, 180]))
        pts = []
        x, y = bx, 63.0
        for k in range(int(ln)):
            a = ang + 0.012 * k * (1 if frond >= 2 else -1)
            x += math.cos(a)
            y += math.sin(a)
            pts.append((x, y, a))
        for i, (x, y, a) in enumerate(pts):
            disc(c, x, y, 0.7, shade(tone, 0.8))
            if i % 3 == 0 and i > 3:
                leaf = (1.0 - i / len(pts)) * 7 + 2
                for side in (-1, 1):
                    la = a + side * 1.1
                    stroke(c, (x, y), (x + math.cos(la) * leaf * 0.6, y + math.sin(la) * leaf * 0.6 - 1),
                           (x + math.cos(la) * leaf, y + math.sin(la) * leaf - 2), 1.1, 0.4,
                           shade(tone, 1.0 + 0.1 * side))
    return tint_match(edge_shade(c), "fern")


def tall_grass(top):
    tones = [gray(150), gray(170), gray(190), gray(205)]
    if top:
        c = blade_set(320, 14, 20, 56, 63, tones, rmax=1.4)
    else:
        c = blade_set(321, 22, 66, 80, 63, tones, rmax=1.8, lean=6)
    return tint_match(edge_shade(c), "tall_grass_top" if top else "tall_grass_bottom")


STEM = [(52, 110, 32), (66, 134, 40), (84, 156, 52)]


def stem_with_leaves(c, seed, top_y, x0=32, leaves=2):
    rnd = random.Random(seed)
    stroke(c, (x0, 64), (x0 + rnd.uniform(-3, 3), (64 + top_y) / 2), (x0, top_y), 1.3, 1.1, STEM[1])
    for i in range(leaves):
        y = 60 - i * 9 - rnd.uniform(0, 4)
        side = -1 if i % 2 == 0 else 1
        stroke(c, (x0, y), (x0 + side * 7, y - 4), (x0 + side * 12, y - 9), 2.2, 0.5, STEM[2])


def flower_head(c, kind, cx, cy):
    if kind == "red":  # poppy: four broad petals, a dark centre
        for a in range(4):
            ang = a * math.pi / 2 + math.pi / 4
            disc(c, cx + math.cos(ang) * 4.5, cy + math.sin(ang) * 4.5, 5.0,
                 lambda x, y: (214, 38, 30) if (x + y) % 5 else (236, 64, 50))
        disc(c, cx, cy, 2.5, (40, 24, 28))
        disc(c, cx - 0.5, cy - 0.5, 1.0, (70, 70, 30))
    elif kind == "yellow":  # dandelion: a fluffy disc
        rnd = random.Random(7)
        for _ in range(140):
            a, r = rnd.uniform(0, 2 * math.pi), rnd.uniform(0, 8.5)
            put(c, int(cx + math.cos(a) * r), int(cy + math.sin(a) * r * 0.85),
                rnd.choice([(246, 210, 40), (252, 230, 70), (226, 176, 22)]))
        disc(c, cx, cy, 3.0, (236, 190, 26))
    elif kind == "blue":  # cornflower: spiky ray petals
        for a in range(10):
            ang = a * 2 * math.pi / 10
            stroke(c, (cx, cy), (cx + math.cos(ang) * 4, cy + math.sin(ang) * 4),
                   (cx + math.cos(ang) * 9, cy + math.sin(ang) * 9), 1.6, 0.8, (70, 110, 226) if a % 2 else (96, 140, 240))
        disc(c, cx, cy, 2.6, (40, 50, 130))
    elif kind == "white":  # daisy: a ring of petals, yellow middle
        for a in range(12):
            ang = a * 2 * math.pi / 12
            stroke(c, (cx, cy), (cx + math.cos(ang) * 4, cy + math.sin(ang) * 4),
                   (cx + math.cos(ang) * 8.5, cy + math.sin(ang) * 8.5), 1.8, 1.2,
                   (246, 246, 240) if a % 2 else (222, 224, 230))
        disc(c, cx, cy, 3.2, (238, 196, 40))
        disc(c, cx + 0.7, cy + 0.7, 1.4, (200, 150, 20))
    elif kind == "purple":  # a spike of small florets
        for i in range(9):
            y = cy + 10 - i * 3
            w = 3.2 - i * 0.25
            for side in (-1, 1):
                disc(c, cx + side * w * 0.7, y, max(1.0, w * 0.75), (150, 92, 200) if i % 2 else (124, 70, 178))
        disc(c, cx, cy - 14, 1.4, (174, 120, 220))


def flower(kind, seed):
    c = canvas()
    top = 26 if kind != "purple" else 34
    stem_with_leaves(c, seed, top)
    flower_head(c, kind, 32, 22 if kind != "purple" else 30)
    return edge_shade(c, 1.08, 0.82)


def sunflower(top):
    c = canvas()
    if not top:
        stroke(c, (32, 64), (30, 32), (32, 0), 2.2, 2.0, STEM[1])
        for i, (y, side) in enumerate(((54, -1), (40, 1), (26, -1), (12, 1))):
            stroke(c, (32, y), (32 + side * 10, y - 8), (32 + side * 20, y - 6), 3.6, 0.8, STEM[2 if i % 2 else 0])
        return edge_shade(c, 1.08, 0.82)
    stroke(c, (32, 64), (33, 50), (32, 30), 2.0, 2.0, STEM[1])
    stroke(c, (32, 54), (40, 48), (48, 50), 3.0, 0.6, STEM[2])
    cx, cy = 32, 24
    for a in range(18):  # petals
        ang = a * 2 * math.pi / 18
        stroke(c, (cx + math.cos(ang) * 9, cy + math.sin(ang) * 9),
               (cx + math.cos(ang) * 13, cy + math.sin(ang) * 13),
               (cx + math.cos(ang) * 18, cy + math.sin(ang) * 18), 3.0, 1.0,
               (250, 204, 30) if a % 2 else (236, 176, 18))
    rnd = random.Random(400)
    disc(c, cx, cy, 10.5, lambda x, y: rnd.choice([(92, 56, 24), (110, 70, 30), (74, 44, 20), (124, 84, 34)]))
    return edge_shade(c, 1.08, 0.82)


def dead_bush():
    c = canvas()
    rnd = random.Random(410)
    cols = [(122, 82, 40), (140, 98, 50), (104, 68, 34)]

    def branch(x, y, ang, ln, w, depth):
        ex, ey = x + math.cos(ang) * ln, y + math.sin(ang) * ln
        stroke(c, (x, y), ((x + ex) / 2 + rnd.uniform(-2, 2), (y + ey) / 2), (ex, ey), w, max(0.5, w * 0.6),
               rnd.choice(cols))
        if depth > 0:
            for _ in range(2):
                branch(ex, ey, ang + rnd.uniform(-0.7, 0.7), ln * 0.68, max(0.5, w * 0.7), depth - 1)

    for a in (-2.2, -1.75, -1.4, -0.95):
        branch(32, 63, a, 15, 1.4, 3)
    return edge_shade(c, 1.1, 0.8)


def seagrass():
    c = canvas()
    rnd = random.Random(420)
    for _ in range(10):
        bx = rnd.uniform(8, 56)
        h = rnd.uniform(30, 62)
        ph = rnd.uniform(0, 6)
        col = rnd.choice([(40, 122, 40), (54, 146, 52), (34, 104, 44)])
        for k in range(int(h * 2)):
            y = 63 - k / 2
            x = bx + math.sin(k / 2 * 0.18 + ph) * 3
            disc(c, x, y, 1.6 * (1 - k / (h * 2)) + 0.5, col)
    return edge_shade(c, 1.12, 0.8)


def kelp(top):
    c = canvas()
    rnd = random.Random(430 + top)
    stalk = (66, 110, 30)
    end = 18 if top else -2
    for k in range(int((64 - end) * 2)):
        y = 63.5 - k / 2
        disc(c, 32 + math.sin(y * 0.15) * 2, y, 1.3, stalk)
    for i, y in enumerate(range(58, end + 4, -10)):
        side = -1 if i % 2 else 1
        x = 32 + math.sin(y * 0.15) * 2
        stroke(c, (x, y), (x + side * 9, y - 8), (x + side * 13, y - 18), 3.2, 0.8, (82, 140, 38) if i % 2 else (70, 124, 34))
        disc(c, x + side * 2.5, y + 1, 1.8, (170, 150, 52))  # bladder
    if top:
        stroke(c, (32 + math.sin(18 * 0.15) * 2, 20), (36, 10), (30, 2), 2.8, 0.6, (90, 150, 44))
    return edge_shade(c, 1.12, 0.8)


def dry_grass():
    c = blade_set(440, 15, 18, 46, 63, [(196, 170, 104), (176, 148, 86), (214, 190, 124), (160, 132, 76)], lean=16)
    return edge_shade(c, 1.08, 0.84)


def bush():
    c = canvas()
    rnd = random.Random(450)
    for _ in range(120):  # a dome of leaves
        a = rnd.uniform(math.pi, 2 * math.pi)
        r = math.sqrt(rnd.random()) * 26
        x, y = 32 + math.cos(a) * r, 62 + math.sin(a) * r * 1.05
        v = rnd.uniform(140, 210)
        disc(c, x, y, rnd.uniform(2.0, 3.6), lambda xx, yy, v=v, x=x, y=y: gray(v * (1.1 if xx + yy < x + y else 0.9)))
    return tint_match(edge_shade(c), "bush")


def reeds(top):
    c = canvas()
    rnd = random.Random(460)
    stems = [(18, 0), (30, 1), (44, 2)]
    for x, i in stems:
        col = STEM[i % 3]
        if not top:
            stroke(c, (x, 64), (x + 2, 32), (x + 1, -1), 1.4, 1.3, col)
            stroke(c, (x, 60), (x - 6 + 12 * (i % 2), 40), (x - 9 + 18 * (i % 2), 22), 1.8, 0.5, STEM[(i + 1) % 3])
        else:
            h = (18, 8, 24)[i]
            stroke(c, (x + 1, 64), (x + 2, (64 + h) / 2), (x + 1, h), 1.3, 1.2, col)
            for y in range(h + 2, h + 16):  # the cattail head
                for dx in range(-2, 3):
                    shade_k = 1.15 if dx < 0 else 0.85 if dx > 0 else 1.0
                    put(c, x + 1 + dx, y, shade((116, 70, 36), shade_k * (0.95 + rnd.random() * 0.1)))
            stroke(c, (x + 1, h + 2), (x + 1, h - 2), (x + 1, h - 6), 0.7, 0.5, (150, 130, 80))
    if not top:
        c = blade_set(461, 6, 20, 40, 63, [(70, 130, 46), (86, 150, 56)], rmax=1.6, out=c)
    return edge_shade(c, 1.1, 0.82)


# --- all of them ------------------------------------------------------------------------------------------------

def main():
    os.makedirs(OUT, exist_ok=True)
    tex = {
        "stone": stone,
        "dirt": dirt,
        "grass_block_top": grass_top,
        "grass_block_side": grass_side,
        "sand": lambda: sand("sand", 30),
        "powder_snow": lambda: sand("powder_snow", 31),
        "torch": torch,
        "oak_log": lambda: log_side("oak_log", 50),
        "oak_log_top": lambda: log_top("oak_log_top", "oak_log", 51),
        "birch_log": birch_side,
        "birch_log_top": lambda: log_top("birch_log_top", "birch_log", 52),
        "spruce_log": lambda: log_side("spruce_log", 53),
        "spruce_log_top": lambda: log_top("spruce_log_top", "spruce_log", 54),
        "oak_leaves": lambda: leaves("oak_leaves", 55),
        "birch_leaves": lambda: leaves("birch_leaves", 56, 120, (2.0, 3.6)),
        "spruce_leaves": lambda: leaves("spruce_leaves", 57, 160, (1.6, 3.0)),
        "lava": lava,
        "sandstone": sandstone,
        "limestone": limestone,
        "shale": shale,
        "conglomerate": conglomerate,
        "slate": slate,
        "marble": marble,
        "granite": lambda: grains("granite", 150, 140),
        "diorite": lambda: grains("diorite", 151, 120, specks=0.04),
        "basalt": basalt,
        "gabbro": lambda: grains("gabbro", 152, 110),
        "coal_ore": lambda: ore("coal_ore", 300, 5),
        "iron_ore": lambda: ore("iron_ore", 301, 5),
        "copper_ore": lambda: ore("copper_ore", 302, 5),
        "tin_ore": lambda: ore("tin_ore", 303, 5),
        "short_grass": short_grass,
        "fern": fern,
        "tall_grass_bottom": lambda: tall_grass(False),
        "tall_grass_top": lambda: tall_grass(True),
        "red_flower": lambda: flower("red", 330),
        "yellow_flower": lambda: flower("yellow", 331),
        "blue_flower": lambda: flower("blue", 332),
        "white_flower": lambda: flower("white", 333),
        "purple_flower": lambda: flower("purple", 334),
        "sunflower_bottom": lambda: sunflower(False),
        "sunflower_top": lambda: sunflower(True),
        "dead_bush": dead_bush,
        "seagrass": seagrass,
        "kelp": lambda: kelp(False),
        "kelp_top": lambda: kelp(True),
        "dry_grass": dry_grass,
        "bush": bush,
        "reeds_bottom": lambda: reeds(False),
        "reeds_top": lambda: reeds(True),
        "red_sand": lambda: sand("red_sand", 32),
        "gravel": gravel,
        "mud": lambda: smooth("mud", 33, 0.35),
        "clay": lambda: smooth("clay", 34, 0.3),
        "podzol_top": podzol_top_px,
        "podzol_side": podzol_side,
        "coarse_dirt": coarse_dirt,
        "snowy_grass_side": snowy_grass_side,
        "ice": lambda: ice("ice", 35, 3),
        "packed_ice": lambda: ice("packed_ice", 36, 7),
        "terracotta": lambda: smooth("terracotta", 37, 0.8, 8),
        "terracotta_orange": lambda: smooth("terracotta_orange", 38, 0.8, 8),
        "terracotta_red": lambda: smooth("terracotta_red", 39, 0.8, 8),
        "terracotta_yellow": lambda: smooth("terracotta_yellow", 40, 0.8, 8),
        "terracotta_white": lambda: smooth("terracotta_white", 41, 0.8, 8),
        "terracotta_brown": lambda: smooth("terracotta_brown", 42, 0.8, 8),
        "cactus_side": cactus_side,
        "cactus_top": cactus_top,
        "jungle_log": lambda: log_side("jungle_log", 58),
        "jungle_log_top": lambda: log_top("jungle_log_top", "jungle_log", 59),
        "jungle_leaves": lambda: leaves("jungle_leaves", 60, 90, (3.0, 5.0)),
        "acacia_log": lambda: log_side("acacia_log", 61),
        "acacia_log_top": lambda: log_top("acacia_log_top", "acacia_log", 62),
        "acacia_leaves": lambda: leaves("acacia_leaves", 63, 100, (2.2, 3.8)),
        "planks": planks,
        "water": water,
    }
    import sys
    only = set(sys.argv[1:])
    for name, fn in tex.items():
        if only and name not in only:
            continue
        save(name, fn())
        print(name)


if __name__ == "__main__":
    main()

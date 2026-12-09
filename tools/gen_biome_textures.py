#!/usr/bin/env python3
"""Generates the 16x16 biome block textures in textures/blocks/ (deterministic, seamlessly tiling).

Ground: red sand, gravel, mud, clay, podzol (top and side), coarse dirt, snowy grass side, ice, packed ice and six
terracottas (the badlands' colour bands). Cactus (side and top). Jungle and acacia logs (bark and rings) and leaves
(greyscale cut-out, tinted by the game). Plants: dry grass (its own colour), bush (grey, tinted), reeds (two
halves, the top with a cattail head).

The snowy grass and podzol sides are drawn over the existing dirt.png, so run this after it exists.

    python3 tools/gen_biome_textures.py
"""
import math
import os
import random

from PIL import Image

S = 16
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "textures", "blocks")


def clamp(v):
    return max(0, min(255, int(round(v))))


def mix(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def shade(rgb, f):
    return tuple(c * f for c in rgb)


def save(name, px):
    """px rows of (r, g, b), or None for a transparent texel (saved as RGBA then)."""
    cutout = any(c is None for row in px for c in row)
    img = Image.new("RGBA" if cutout else "RGB", (S, S), (0, 0, 0, 0) if cutout else (0, 0, 0))
    for y in range(S):
        for x in range(S):
            c = px[y][x]
            if c is None:
                continue
            c = tuple(clamp(v) for v in c)
            img.putpixel((x, y), (*c, 255) if cutout else c)
    img.save(os.path.join(OUT, name + ".png"))


def load(name):
    img = Image.open(os.path.join(OUT, name + ".png")).convert("RGB")
    return [[img.getpixel((x, y)) for x in range(S)] for y in range(S)]


def value_noise(seed, cells):
    """Smooth tiling noise in [0, 1] on a cells x cells lattice over the texture."""
    rnd = random.Random(seed)
    grid = [[rnd.random() for _ in range(cells)] for _ in range(cells)]

    def at(x, y):
        fx, fy = x * cells / S, y * cells / S
        x0, y0 = int(fx) % cells, int(fy) % cells
        x1, y1 = (x0 + 1) % cells, (y0 + 1) % cells
        tx, ty = fx - int(fx), fy - int(fy)
        tx, ty = tx * tx * (3 - 2 * tx), ty * ty * (3 - 2 * ty)
        a = grid[y0][x0] + (grid[y0][x1] - grid[y0][x0]) * tx
        b = grid[y1][x0] + (grid[y1][x1] - grid[y1][x0]) * tx
        return a + (b - a) * ty

    return at


def speckled(seed, base, spread, grain=0.12, cells=4):
    """Base colour with soft mottling and per-texel grain."""
    rnd = random.Random(seed)
    n = value_noise(seed + 1, cells)
    return [[shade(base, 1.0 + (n(x, y) - 0.5) * spread + (rnd.random() - 0.5) * grain) for x in range(S)]
            for y in range(S)]


def sprinkle(px, seed, colors, count, size=1):
    rnd = random.Random(seed)
    for _ in range(count):
        x, y = rnd.randrange(S), rnd.randrange(S)
        c = rnd.choice(colors)
        for dy in range(size):
            for dx in range(size):
                if size > 1 and rnd.random() < 0.3:
                    continue
                px[(y + dy) % S][(x + dx) % S] = shade(c, 0.9 + rnd.random() * 0.2)
    return px


# ---- Ground ----

def sand_like(seed, base, light, dark):
    px = speckled(seed, base, 0.10, 0.10, 4)
    sprinkle(px, seed + 1, [light], 22)
    sprinkle(px, seed + 2, [dark], 16)
    return px


def gravel():
    """Rounded pebbles of different greys and browns, with dark gaps between them."""
    rnd = random.Random(301)
    gap = (82, 78, 76)
    px = [[shade(gap, 0.9 + rnd.random() * 0.15) for _ in range(S)] for _ in range(S)]
    colors = [(150, 146, 142), (128, 124, 122), (170, 164, 156), (118, 108, 100), (140, 132, 120)]
    for _ in range(26):
        cx, cy = rnd.randrange(S), rnd.randrange(S)
        r = rnd.choice([1.0, 1.4, 1.8])
        c = rnd.choice(colors)
        for dy in range(-2, 3):
            for dx in range(-2, 3):
                d = math.hypot(dx, dy)
                if d > r:
                    continue
                # Lit from the top left: a highlight and a shaded lower-right edge.
                f = 1.12 if dx + dy < -1 else 0.82 if dx + dy > 1 else 1.0
                px[(cy + dy) % S][(cx + dx) % S] = shade(c, f * (0.95 + rnd.random() * 0.1))
    return px


def mud():
    px = speckled(311, (64, 56, 52), 0.25, 0.08, 4)
    sprinkle(px, 312, [(86, 78, 72), (96, 88, 82)], 14)  # wet glints
    sprinkle(px, 313, [(46, 40, 38)], 12)
    return px


def clay():
    px = speckled(321, (158, 164, 176), 0.10, 0.05, 2)
    sprinkle(px, 322, [(140, 146, 158)], 10, 2)
    return px


def podzol_top():
    """Dark brown soil strewn with orange needles and darker humus."""
    rnd = random.Random(331)
    px = speckled(331, (96, 66, 34), 0.25, 0.12, 4)
    for _ in range(18):  # needles: short diagonal strokes
        x, y = rnd.randrange(S), rnd.randrange(S)
        dx = rnd.choice([-1, 1])
        c = rnd.choice([(150, 96, 40), (128, 82, 36), (170, 112, 50)])
        for t in range(rnd.randint(2, 3)):
            px[(y + t) % S][(x + dx * t) % S] = shade(c, 0.9 + rnd.random() * 0.2)
    sprinkle(px, 332, [(60, 40, 22)], 16)
    return px


def overhang(base, top, seed, depth_lo, depth_hi):
    """A side texture: `base` with the top rows of `top` hanging over it by a ragged edge."""
    rnd = random.Random(seed)
    px = [row[:] for row in base]
    for x in range(S):
        d = rnd.randint(depth_lo, depth_hi)
        for y in range(d):
            px[y][x] = top[y][x]
        if rnd.random() < 0.4:  # a shaded lip under the overhang
            px[d][x] = shade(px[d][x], 0.8)
    return px


def coarse_dirt(dirt):
    px = [[shade(c, 1.0) for c in row] for row in dirt]
    sprinkle(px, 341, [(110, 104, 98), (90, 84, 80), (132, 124, 116)], 22)
    sprinkle(px, 342, [(70, 50, 34)], 10)
    return px


def ice():
    """Translucent-looking blue, with pale streaks and a few fine cracks."""
    rnd = random.Random(351)
    n = value_noise(352, 4)
    px = [[mix((126, 166, 228), (178, 206, 246), n(x, y)) for x in range(S)] for y in range(S)]
    for _ in range(3):  # streaks running diagonally
        x, y = rnd.randrange(S), rnd.randrange(S)
        for t in range(rnd.randint(4, 9)):
            px[(y + t) % S][(x + t) % S] = mix(px[(y + t) % S][(x + t) % S], (226, 238, 252), 0.6)
    for _ in range(2):  # cracks
        x, y = rnd.randrange(S), rnd.randrange(S)
        for t in range(rnd.randint(4, 8)):
            px[y % S][x % S] = (236, 244, 255)
            x += rnd.choice([1, 1, 0])
            y += rnd.choice([0, 1])
    return px


def packed_ice():
    rnd = random.Random(361)
    px = speckled(361, (150, 182, 232), 0.08, 0.04, 2)
    for _ in range(4):
        x, y = rnd.randrange(S), rnd.randrange(S)
        for t in range(rnd.randint(3, 7)):
            px[y % S][(x + t) % S] = mix(px[y % S][(x + t) % S], (204, 222, 248), 0.5)
    return px


def terracotta(seed, base):
    px = speckled(seed, base, 0.08, 0.06, 3)
    sprinkle(px, seed + 1, [shade(base, 0.85), shade(base, 1.1)], 10)
    return px


# ---- Cactus ----

def cactus_side():
    """Vertical ribs, darker grooves between them, pale spines."""
    rnd = random.Random(401)
    base, rib, groove = (76, 120, 44), (100, 150, 58), (50, 86, 30)
    px = []
    for y in range(S):
        row = []
        for x in range(S):
            c = rib if x % 4 == 1 else groove if x % 4 == 3 else base
            row.append(shade(c, 0.94 + rnd.random() * 0.1))
        px.append(row)
    for _ in range(14):
        x = rnd.choice([1, 5, 9, 13])
        y = rnd.randrange(S)
        px[y][x] = (222, 216, 176)
    return px


def cactus_top():
    rnd = random.Random(411)
    px = []
    for y in range(S):
        row = []
        for x in range(S):
            r = math.hypot(x - 7.5, y - 7.5)
            c = (88, 136, 50) if int(r) % 3 else (64, 104, 36)
            if x in (0, S - 1) or y in (0, S - 1):
                c = (50, 86, 30)
            row.append(shade(c, 0.94 + rnd.random() * 0.1))
        px.append(row)
    return px


# ---- Trees ----

def bark(seed, base, groove, light, moss=None):
    """Vertical grooves that wander a little, with lighter ridges between them (and optional moss)."""
    rnd = random.Random(seed)
    profile = [rnd.choice([0.0, 0.0, 0.5, 1.0]) for _ in range(S)]
    px = [[shade(light if profile[x] >= 1.0 else base, 0.92 + rnd.random() * 0.16) for x in range(S)]
          for _ in range(S)]
    for _ in range(6):
        x, y0 = rnd.randrange(S), rnd.randrange(S)
        for d in range(rnd.randint(5, 13)):
            y = (y0 + d) % S
            if rnd.random() < 0.15:
                x = (x + rnd.choice([-1, 1])) % S
            px[y][x] = shade(groove, 0.9 + rnd.random() * 0.2)
    if moss:
        sprinkle(px, seed + 9, [moss], 9, 2)
    return px


def log_top(seed, bark_px, inner, ring):
    rnd = random.Random(seed)
    px = [[(0, 0, 0)] * S for _ in range(S)]
    for y in range(S):
        for x in range(S):
            if x in (0, S - 1) or y in (0, S - 1):
                px[y][x] = bark_px[y][x]
                continue
            dx, dy = abs(x - 7.5), abs(y - 7.5)
            r = max(dx, dy) * 0.7 + math.hypot(dx, dy) * 0.3
            band = int(r + 0.5) % 2 == 0
            px[y][x] = shade(ring if band and r > 1.2 else inner, 0.94 + rnd.random() * 0.1)
    return px


def leaves(seed, density, gaps):
    """Greyscale clumps: bright leaf clusters on a darker interior, with see-through gaps."""
    rnd = random.Random(seed)
    v = [[0.0] * S for _ in range(S)]
    for _ in range(int(S * S * density / 3)):
        cx, cy = rnd.randrange(S), rnd.randrange(S)
        b = 0.6 + rnd.random() * 0.4
        for dy in range(-1, 2):
            for dx in range(-1, 2):
                if abs(dx) + abs(dy) == 2 and rnd.random() < 0.7:
                    continue
                light = 1.0 if (dx, dy) in ((-1, -1), (0, -1)) else 0.8 if dx + dy <= 0 else 0.6
                x, y = (cx + dx) % S, (cy + dy) % S
                v[y][x] = max(v[y][x], b * light)
    px = [[None] * S for _ in range(S)]
    for y in range(S):
        for x in range(S):
            if v[y][x] > 0:
                g = 60 + v[y][x] * 175
            elif rnd.random() < gaps:
                continue
            else:
                g = 30 + rnd.random() * 25
            px[y][x] = (g, g, g)
    return px


# ---- Plants ----

def blank():
    return [[None] * S for _ in range(S)]


def put(px, x, y, c):
    if 0 <= x < S and 0 <= y < S:
        px[y][x] = c


def blade(px, rnd, x, top, lean, lo, hi, bottom=15):
    """A blade from the bottom row up to `top`, drifting sideways by `lean`, shaded lo (foot) to hi (tip)."""
    length = bottom - top
    for i in range(length + 1):
        t = i / max(1, length)
        put(px, int(round(x + lean * t * t)), bottom - i, mix(lo, hi, t))


def dry_grass():
    rnd = random.Random(501)
    px = blank()
    for x in [1, 2, 4, 5, 7, 8, 10, 11, 13, 14]:
        lo = shade((150, 120, 64), 0.9 + rnd.random() * 0.2)
        hi = shade((222, 196, 124), 0.9 + rnd.random() * 0.15)
        blade(px, rnd, x + rnd.choice([0, 0, 1]), rnd.randint(2, 9), rnd.choice([-3, -2, -1, 1, 2, 3]), lo, hi)
    # A few seed heads.
    for _ in range(3):
        x, y = rnd.randrange(2, 14), rnd.randrange(1, 6)
        if px[y][x] is not None:
            put(px, x, y - 1, (230, 210, 150))
    return px


def bush():
    """A low rounded shrub: greyscale leaf clusters (tinted green by the game) on a few twigs."""
    rnd = random.Random(511)
    px = blank()
    for _ in range(18):
        cx, cy = rnd.randrange(2, 14), rnd.randrange(5, 15)
        # Keep the clump roughly dome shaped.
        if math.hypot((cx - 7.5) / 7.0, (cy - 15.0) / 11.0) > 1.0:
            continue
        b = 0.45 + rnd.random() * 0.55
        for dy in range(-1, 2):
            for dx in range(-1, 2):
                if abs(dx) + abs(dy) == 2 and rnd.random() < 0.8:
                    continue
                if abs(dx) + abs(dy) == 1 and rnd.random() < 0.25:
                    continue
                light = 1.0 if dy < 0 else 0.7 if dy == 0 else 0.5
                g = 70 + b * light * 170
                put(px, cx + dx, cy + dy, (g, g, g))
    for x in (5, 8, 10):  # twigs at the foot (dark grey, tinted too)
        for y in range(13, 16):
            put(px, x, y, (52, 48, 44))
    return px


def reeds(upper):
    """Tall green stalks with narrow leaves; the upper half carries brown cattail heads."""
    rnd = random.Random(521 + upper)
    px = blank()
    stalk, leaf = (82, 128, 50), (104, 150, 62)
    columns = [3, 7, 11, 13]
    for i, x in enumerate(columns):
        top = 0 if not upper else rnd.randint(2, 6)
        for y in range(top, S):
            put(px, x, y, shade(stalk, 0.85 + 0.25 * (1 - y / S) + rnd.random() * 0.05))
        if upper and i != 2:
            # Cattail: a brown sausage near the top of the stalk, a thin spike above it.
            for y in range(top + 1, top + 5):
                put(px, x, y, shade((112, 72, 40), 0.9 + rnd.random() * 0.15))
                put(px, x + 1, y, shade((96, 62, 34), 0.9 + rnd.random() * 0.15))
            put(px, x, top, (150, 140, 90))
    # Leaves curving out from the stalks.
    for _ in range(5 if upper else 7):
        x = rnd.choice(columns)
        y0 = rnd.randint(4 if upper else 0, 14)
        d = rnd.choice([-1, 1])
        for t in range(rnd.randint(3, 6)):
            put(px, x + d * (1 + t // 2), y0 - t, shade(leaf, 0.85 + rnd.random() * 0.2))
    return px


def main():
    os.makedirs(OUT, exist_ok=True)
    dirt = load("dirt")
    snow = load("powder_snow")

    save("red_sand", sand_like(201, (190, 102, 44), (214, 130, 66), (156, 80, 34)))
    save("gravel", gravel())
    save("mud", mud())
    save("clay", clay())
    podzol = podzol_top()
    save("podzol_top", podzol)
    save("podzol_side", overhang(dirt, podzol, 333, 2, 4))
    save("coarse_dirt", coarse_dirt(dirt))
    save("snowy_grass_side", overhang(dirt, snow, 343, 2, 5))
    save("ice", ice())
    save("packed_ice", packed_ice())

    save("terracotta", terracotta(601, (152, 94, 68)))
    save("terracotta_orange", terracotta(611, (162, 84, 38)))
    save("terracotta_red", terracotta(621, (143, 61, 47)))
    save("terracotta_yellow", terracotta(631, (186, 133, 36)))
    save("terracotta_white", terracotta(641, (210, 178, 161)))
    save("terracotta_brown", terracotta(651, (77, 51, 36)))

    save("cactus_side", cactus_side())
    save("cactus_top", cactus_top())

    jungle = bark(701, (86, 68, 40), (56, 42, 24), (106, 86, 52), moss=(70, 96, 40))
    save("jungle_log", jungle)
    save("jungle_log_top", log_top(702, jungle, (170, 124, 80), (140, 100, 62)))
    acacia = bark(711, (104, 98, 90), (70, 66, 60), (124, 118, 108))
    save("acacia_log", acacia)
    save("acacia_log_top", log_top(712, acacia, (180, 96, 52), (150, 78, 40)))
    save("jungle_leaves", leaves(721, 0.85, 0.5))
    save("acacia_leaves", leaves(731, 0.5, 0.75))

    save("dry_grass", dry_grass())
    save("bush", bush())
    save("reeds_bottom", reeds(0))
    save("reeds_top", reeds(1))


if __name__ == "__main__":
    main()

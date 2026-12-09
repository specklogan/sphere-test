#!/usr/bin/env python3
"""Generates the 16x16 underground block textures in textures/blocks/ (deterministic, seamlessly tiling).

Stone types: sandstone (warm, fine horizontal bedding), limestone (pale, with fossil flecks), shale (dark, thinly
laminated), conglomerate (pebbles in a sandy matrix), slate (blue-grey with diagonal cleavage), marble (white with
grey veins), granite (pink-grey, coarse speckle), diorite (white with black specks), basalt (near black, fine),
gabbro (dark, coarse green-black grains). Ores: coloured mineral clumps over the existing stone.png. Lava: bright
orange with darker crust swirls.

    python3 tools/gen_stone_textures.py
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
    img = Image.new("RGB", (S, S))
    for y in range(S):
        for x in range(S):
            img.putpixel((x, y), tuple(clamp(c) for c in px[y][x]))
    img.save(os.path.join(OUT, name + ".png"))


def value_noise(seed, cells):
    """Smooth tiling noise in [0, 1] on a cells x cells lattice over the 16x16 texture."""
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
    px = []
    for y in range(S):
        row = []
        for x in range(S):
            f = 1.0 + (n(x, y) - 0.5) * spread + (rnd.random() - 0.5) * grain
            row.append(shade(base, f))
        px.append(row)
    return px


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


def sandstone():
    rnd = random.Random(101)
    base = (216, 196, 142)
    px = speckled(100, base, 0.10, 0.08)
    # Bedding: a few horizontal lines, slightly darker, broken here and there.
    for y in (3, 4, 9, 13):
        f = 0.88 if y != 4 else 0.94
        for x in range(S):
            if rnd.random() < 0.85:
                px[y][x] = shade(px[y][x], f)
    return px


def limestone():
    px = speckled(110, (198, 192, 172), 0.12, 0.08)
    sprinkle(px, 111, [(168, 160, 138), (150, 144, 124)], 10)
    # Small shell-like flecks: a lighter texel with a darker one beside it.
    rnd = random.Random(112)
    for _ in range(4):
        x, y = rnd.randrange(S), rnd.randrange(S)
        px[y][x] = (226, 222, 206)
        px[y][(x + 1) % S] = (156, 148, 128)
    return px


def shale():
    rnd = random.Random(121)
    px = []
    tones = [0.82 + rnd.random() * 0.3 for _ in range(S)]  # one tone per lamina (row)
    for y in range(S):
        row = []
        for x in range(S):
            f = tones[y] * (0.95 + rnd.random() * 0.1)
            row.append(shade((86, 86, 92), f))
        px.append(row)
    # Fissures along the laminae.
    for _ in range(3):
        y, x0 = rnd.randrange(S), rnd.randrange(S)
        for d in range(rnd.randint(4, 9)):
            px[y][(x0 + d) % S] = (52, 52, 58)
    return px


def conglomerate():
    rnd = random.Random(131)
    px = speckled(130, (164, 146, 116), 0.12, 0.14)
    pebbles = [(120, 116, 112), (190, 178, 160), (140, 100, 80), (96, 96, 104), (176, 150, 120)]
    for _ in range(9):
        cx, cy = rnd.randrange(S), rnd.randrange(S)
        r = rnd.choice([1.0, 1.4, 1.8])
        c = rnd.choice(pebbles)
        for dy in range(-2, 3):
            for dx in range(-2, 3):
                d = math.hypot(dx, dy)
                if d <= r:
                    light = 1.12 if dx + dy < 0 else 0.92 if dx + dy > 0 else 1.0
                    px[(cy + dy) % S][(cx + dx) % S] = shade(c, light * (0.95 + rnd.random() * 0.08))
    return px


def slate():
    rnd = random.Random(141)
    px = speckled(140, (80, 88, 100), 0.08, 0.06)
    # Cleavage: parallel diagonal planes.
    for x in range(S):
        for y in range(S):
            if (x + 2 * y) % 7 == 0:
                px[y][x] = shade(px[y][x], 0.8)
            elif (x + 2 * y) % 7 == 1 and rnd.random() < 0.6:
                px[y][x] = shade(px[y][x], 1.1)
    return px


def marble():
    rnd = random.Random(151)
    px = speckled(150, (228, 226, 220), 0.06, 0.04)
    # Veins: random walks that wrap around the edges.
    for v in range(3):
        x, y = rnd.uniform(0, S), rnd.uniform(0, S)
        angle = rnd.uniform(0, math.pi)
        dark = (150, 150, 156) if v < 2 else (186, 186, 190)
        for _ in range(26):
            px[int(y) % S][int(x) % S] = shade(dark, 0.95 + rnd.random() * 0.1)
            angle += rnd.uniform(-0.6, 0.6)
            x += math.cos(angle)
            y += math.sin(angle)
    return px


def granite():
    px = speckled(160, (172, 124, 108), 0.14, 0.14, cells=8)
    sprinkle(px, 161, [(214, 176, 160), (200, 160, 150)], 30)
    sprinkle(px, 162, [(64, 56, 58), (88, 80, 82)], 18)
    sprinkle(px, 163, [(226, 220, 214)], 8)
    return px


def diorite():
    px = speckled(170, (206, 206, 204), 0.08, 0.08, cells=8)
    sprinkle(px, 171, [(60, 60, 62), (86, 86, 90)], 24)
    sprinkle(px, 172, [(160, 160, 160)], 14, size=2)
    return px


def basalt():
    px = speckled(180, (50, 50, 55), 0.12, 0.08)
    sprinkle(px, 181, [(72, 72, 78)], 12)
    sprinkle(px, 182, [(34, 34, 38)], 10)
    return px


def gabbro():
    px = speckled(190, (64, 68, 64), 0.16, 0.16, cells=8)
    sprinkle(px, 191, [(38, 44, 40), (30, 34, 32)], 26, size=2)
    sprinkle(px, 192, [(104, 110, 104), (90, 100, 92)], 18)
    return px


def load_stone():
    img = Image.open(os.path.join(OUT, "stone.png")).convert("RGB")
    return [[img.getpixel((x, y)) for x in range(S)] for y in range(S)]


def ore(seed, colors, clumps):
    """Mineral clumps on stone: a few 2-4 texel clusters, lit from the top left."""
    rnd = random.Random(seed)
    px = load_stone()
    shapes = [[(0, 0), (1, 0), (0, 1)], [(0, 0), (1, 0), (1, 1), (0, 1)], [(0, 0), (1, 1)], [(0, 0), (1, 0), (2, 1)],
              [(0, 0), (0, 1), (1, 1)]]
    for _ in range(clumps):
        cx, cy = rnd.randrange(S), rnd.randrange(S)
        for dx, dy in rnd.choice(shapes):
            c = colors[0] if dx + dy == 0 else rnd.choice(colors)
            px[(cy + dy) % S][(cx + dx) % S] = shade(c, 0.92 + rnd.random() * 0.16)
    return px


def lava():
    n1 = value_noise(201, 4)
    n2 = value_noise(202, 8)
    px = []
    for y in range(S):
        row = []
        for x in range(S):
            t = n1(x, y) * 0.65 + n2(x, y) * 0.35
            # Hot cracks bright yellow, cooler swirls deep orange-red.
            hot = (255, 214, 92)
            mid = (246, 140, 30)
            cool = (196, 62, 14)
            c = mix(cool, mid, min(1.0, t * 1.6)) if t < 0.62 else mix(mid, hot, min(1.0, (t - 0.62) * 3.0))
            row.append(c)
        px.append(row)
    return px


def main():
    os.makedirs(OUT, exist_ok=True)
    save("sandstone", sandstone())
    save("limestone", limestone())
    save("shale", shale())
    save("conglomerate", conglomerate())
    save("slate", slate())
    save("marble", marble())
    save("granite", granite())
    save("diorite", diorite())
    save("basalt", basalt())
    save("gabbro", gabbro())
    save("coal_ore", ore(301, [(30, 30, 32), (46, 46, 48), (22, 22, 24)], 7))
    save("iron_ore", ore(302, [(216, 176, 146), (196, 150, 118), (230, 196, 168)], 6))
    save("copper_ore", ore(303, [(224, 128, 84), (184, 98, 60), (96, 168, 132)], 6))
    save("tin_ore", ore(304, [(214, 214, 224), (180, 182, 196), (236, 236, 244)], 6))
    save("lava", lava())


if __name__ == "__main__":
    main()

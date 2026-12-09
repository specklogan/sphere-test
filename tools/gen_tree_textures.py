#!/usr/bin/env python3
"""Generates the 16x16 tree block textures in textures/blocks/ (deterministic).

Logs: bark sides with vertical grooves and a ringed top. Leaves: greyscale clumped speckle with see-through
gaps, tinted per vertex by the game (BlockTexFile::Tint::Cutout), so they are drawn grey here.

    python3 tools/gen_tree_textures.py
"""
import math
import os
import random

from PIL import Image

S = 16
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "textures", "blocks")


def clamp(v):
    return max(0, min(255, int(round(v))))


def shade(rgb, f):
    return tuple(clamp(c * f) for c in rgb)


def save(name, px):
    """px rows of (r, g, b), or None for a transparent texel (saved as RGBA then)."""
    cutout = any(c is None for row in px for c in row)
    img = Image.new("RGBA" if cutout else "RGB", (S, S), (0, 0, 0, 0) if cutout else (0, 0, 0))
    for y in range(S):
        for x in range(S):
            if px[y][x] is not None:
                img.putpixel((x, y), (*px[y][x], 255) if cutout else px[y][x])
    img.save(os.path.join(OUT, name + ".png"))


def bark(seed, base, groove, light):
    """Vertical grooves that wander a little, with lighter ridges between them."""
    rnd = random.Random(seed)
    px = [[base] * S for _ in range(S)]
    # Each column gets a ridge profile; grooves are runs of darker texels broken at random heights.
    profile = [rnd.choice([0.0, 0.0, 0.5, 1.0]) for _ in range(S)]
    for x in range(S):
        for y in range(S):
            f = 0.92 + rnd.random() * 0.16
            px[y][x] = shade(light if profile[x] >= 1.0 else base, f)
    for _ in range(6):
        x = rnd.randrange(S)
        y0 = rnd.randrange(S)
        length = rnd.randint(5, 13)
        for d in range(length):
            y = (y0 + d) % S
            if rnd.random() < 0.15:
                x = (x + rnd.choice([-1, 1])) % S
            px[y][x] = shade(groove, 0.9 + rnd.random() * 0.2)
    return px


def birch_bark(seed):
    rnd = random.Random(seed)
    white, grey, dark = (222, 220, 210), (196, 194, 184), (52, 48, 44)
    px = [[shade(white if rnd.random() > 0.25 else grey, 0.95 + rnd.random() * 0.08) for _ in range(S)] for _ in range(S)]
    # Horizontal dark dashes (lenticels), a few wider knots.
    for _ in range(9):
        y = rnd.randrange(S)
        x0 = rnd.randrange(S)
        for d in range(rnd.randint(2, 5)):
            px[y][(x0 + d) % S] = shade(dark, 0.9 + rnd.random() * 0.3)
    for _ in range(2):
        x, y = rnd.randrange(S), rnd.randrange(S)
        for dx, dy in [(0, 0), (1, 0), (0, 1), (1, 1), (-1, 0)]:
            px[(y + dy) % S][(x + dx) % S] = shade(dark, 0.8)
    return px


def log_top(seed, bark_px, inner, ring):
    """Concentric rings inside a one-texel bark border."""
    rnd = random.Random(seed)
    px = [[(0, 0, 0)] * S for _ in range(S)]
    for y in range(S):
        for x in range(S):
            if x in (0, S - 1) or y in (0, S - 1):
                px[y][x] = bark_px[y][x]
                continue
            # Square-ish rings like sawn voxel wood, slightly rounded.
            dx, dy = abs(x - 7.5), abs(y - 7.5)
            r = max(dx, dy) * 0.7 + math.hypot(dx, dy) * 0.3
            band = int(r + 0.5) % 2 == 0
            f = 0.94 + rnd.random() * 0.1
            px[y][x] = shade(ring if band and r > 1.2 else inner, f)
    return px


def leaves(seed, density):
    """Greyscale clumps: bright leaf clusters on a darker interior, with a few deep gaps."""
    rnd = random.Random(seed)
    v = [[0.0] * S for _ in range(S)]
    # Leaf clusters: a lit upper-left texel, mid body, shaded lower-right rim.
    for _ in range(int(S * S * density / 3)):
        cx, cy = rnd.randrange(S), rnd.randrange(S)
        b = 0.6 + rnd.random() * 0.4
        for dy in range(-1, 2):
            for dx in range(-1, 2):
                if abs(dx) + abs(dy) == 2 and rnd.random() < 0.7:
                    continue
                light = 1.0 if (dx, dy) == (-1, -1) or (dx, dy) == (0, -1) else 0.8 if dx + dy <= 0 else 0.6
                x, y = (cx + dx) % S, (cy + dy) % S
                v[y][x] = max(v[y][x], b * light)
    px = [[(0, 0, 0)] * S for _ in range(S)]
    for y in range(S):
        for x in range(S):
            if v[y][x] > 0:
                g = 60 + v[y][x] * 175
            elif rnd.random() < 0.7:
                px[y][x] = None  # a gap between the leaves: see-through (Tint::Cutout)
                continue
            else:
                g = 30 + rnd.random() * 25
            px[y][x] = (clamp(g), clamp(g), clamp(g))
    return px


def main():
    os.makedirs(OUT, exist_ok=True)
    oak = bark(11, (104, 80, 50), (62, 46, 28), (124, 96, 62))
    save("oak_log", oak)
    save("oak_log_top", log_top(12, oak, (176, 142, 92), (146, 112, 70)))

    birch = birch_bark(21)
    save("birch_log", birch)
    save("birch_log_top", log_top(22, birch, (210, 190, 140), (184, 162, 112)))

    spruce = bark(31, (70, 50, 32), (40, 28, 18), (86, 62, 40))
    save("spruce_log", spruce)
    save("spruce_log_top", log_top(32, spruce, (150, 112, 70), (118, 86, 52)))

    save("oak_leaves", leaves(41, 0.55))
    save("birch_leaves", leaves(51, 0.6))
    save("spruce_leaves", leaves(61, 0.75))


if __name__ == "__main__":
    main()

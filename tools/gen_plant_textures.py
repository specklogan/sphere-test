#!/usr/bin/env python3
"""Generates the 16x16 plant textures in textures/blocks/ (deterministic, RGBA with cut-out alpha).

Grass, ferns and tall grass are drawn grey: the game tints them with the biome colour (BlockTexFile::Tint::
CutoutTinted). Flowers, sunflowers, dead bushes and sea plants carry their own colours (Tint::Cutout).

    python3 tools/gen_plant_textures.py
"""
import os
import random

from PIL import Image

S = 16
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "textures", "blocks")

STEM = (64, 122, 38)
STEM_DARK = (44, 92, 28)
LEAF = (78, 142, 46)


class Canvas:
    def __init__(self):
        self.px = [[None] * S for _ in range(S)]

    def set(self, x, y, c):
        if 0 <= x < S and 0 <= y < S:
            self.px[y][x] = c

    def get(self, x, y):
        return self.px[y][x] if 0 <= x < S and 0 <= y < S else None

    def save(self, name):
        img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        for y in range(S):
            for x in range(S):
                c = self.px[y][x]
                if c is not None:
                    img.putpixel((x, y), (*c, 255))
        img.save(os.path.join(OUT, name + ".png"))


def grey(v):
    v = max(0, min(255, int(v)))
    return (v, v, v)


def vary(c, rnd, amount=0.12):
    f = 1.0 + (rnd.random() * 2 - 1) * amount
    return tuple(max(0, min(255, int(ch * f))) for ch in c)


def blade(cv, rnd, x, top, lean, shade_lo=110, shade_hi=230, bottom=15):
    """A grass blade from the bottom row up to `top`, drifting sideways by `lean` over its length."""
    length = bottom - top
    for i in range(length + 1):
        y = bottom - i
        t = i / max(1, length)
        xx = int(round(x + lean * t * t))
        cv.set(xx, y, grey(shade_lo + (shade_hi - shade_lo) * t + rnd.randint(-12, 12)))


def short_grass(seed):
    rnd = random.Random(seed)
    cv = Canvas()
    for x in [1, 3, 4, 6, 7, 9, 10, 12, 14]:
        blade(cv, rnd, x + rnd.choice([0, 0, 1]), rnd.randint(4, 10), rnd.choice([-2, -1, 0, 1, 2]))
    return cv


def tall_grass(seed, upper):
    rnd = random.Random(seed)
    cv = Canvas()
    for x in [0, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15]:
        if upper:
            # Blades continue from the lower half and taper off at different heights.
            blade(cv, rnd, x, rnd.randint(1, 11), rnd.choice([-2, -1, 0, 1, 2]), 150, 235)
        else:
            blade(cv, rnd, x, 0, rnd.choice([-1, 0, 0, 1]), 95, 160)
    return cv


def fern(seed):
    rnd = random.Random(seed)
    cv = Canvas()
    for x0, top, lean in [(3, 5, -2), (8, 2, 0), (12, 6, 2), (6, 8, -1), (10, 9, 1)]:
        length = 15 - top
        for i in range(length + 1):
            y = 15 - i
            t = i / length
            x = int(round(x0 + lean * t))
            cv.set(x, y, grey(120 + 90 * t))
            # Leaflets on both sides, shorter towards the tip.
            if i % 2 == 0 and 2 < i < length:
                reach = 1 if t > 0.7 else 2
                for d in range(1, reach + 1):
                    cv.set(x - d, y - (d - 1), grey(150 + 70 * t + rnd.randint(-10, 10)))
                    cv.set(x + d, y - (d - 1), grey(140 + 70 * t + rnd.randint(-10, 10)))
    return cv


def stem(cv, x, top, color=STEM, bottom=15):
    for y in range(top, bottom + 1):
        cv.set(x, y, color if y % 3 else STEM_DARK)


def leaves(cv, x, y, side):
    cv.set(x + side, y, LEAF)
    cv.set(x + 2 * side, y - 1, LEAF)
    cv.set(x + side, y - 1, STEM)


def flower(seed, kind):
    rnd = random.Random(seed)
    cv = Canvas()
    x = 7
    if kind == "purple":
        # A spike of small purple blossoms up a tall stem.
        stem(cv, x, 3)
        leaves(cv, x, 13, -1)
        leaves(cv, x, 11, 1)
        for y in range(2, 9):
            for dx in (-1, 0, 1):
                if (dx == 0 or (y + dx) % 2 == 0) and not (y == 2 and dx):
                    cv.set(x + dx, y, vary((150, 90, 200) if (x + dx + y) % 3 else (110, 60, 170), rnd))
        return cv

    stem(cv, x, 7)
    leaves(cv, x, 13, -1)
    leaves(cv, x, 11, 1)
    if kind == "red":
        petal, dark = (200, 34, 30), (140, 20, 20)
        for dy in range(-2, 2):
            for dx in range(-2, 3):
                if abs(dx) == 2 and dy in (-2, 1):
                    continue
                cv.set(x + dx, 5 + dy, vary(petal if dy > -2 or abs(dx) < 2 else dark, rnd, 0.08))
        cv.set(x, 4, (40, 30, 30))
        cv.set(x + 1, 4, (60, 40, 30))
    elif kind == "yellow":
        for dy in range(-1, 2):
            for dx in range(-1, 2):
                cv.set(x + dx, 5 + dy, vary((250, 210, 40), rnd, 0.06))
        cv.set(x, 3, (250, 220, 60))
        cv.set(x - 2, 5, (240, 200, 40))
        cv.set(x + 2, 5, (240, 200, 40))
        cv.set(x, 5, (230, 160, 20))
    elif kind == "blue":
        for bx, by in [(x - 1, 4), (x + 1, 4), (x, 3), (x - 2, 6), (x + 2, 6), (x, 6)]:
            for dx, dy in [(0, 0), (1, 0), (0, 1)]:
                cv.set(bx + dx, by + dy, vary((70, 110, 230), rnd, 0.1))
            cv.set(bx, by, (150, 180, 250))
    elif kind == "white":
        for dx, dy in [(0, -2), (0, 2), (-2, 0), (2, 0), (-1, -1), (1, -1), (-1, 1), (1, 1), (-2, -1), (2, 1), (1, -2),
                       (-1, 2)]:
            cv.set(x + dx, 5 + dy, vary((240, 240, 236), rnd, 0.04))
        cv.set(x, 5, (240, 190, 40))
        cv.set(x + 1, 5, (220, 170, 30))
    return cv


def sunflower(seed, upper):
    rnd = random.Random(seed)
    cv = Canvas()
    if not upper:
        for y in range(16):
            cv.set(7, y, STEM)
            cv.set(8, y, STEM_DARK)
        for y, side in [(12, -1), (7, 1), (3, -1)]:
            x = 7 if side < 0 else 8
            for d in range(1, 5):
                cv.set(x + side * d, y - (d // 2), vary(LEAF, rnd))
                if d < 4:
                    cv.set(x + side * d, y - (d // 2) + 1, vary(STEM, rnd))
        return cv
    for y in range(10, 16):
        cv.set(7, y, STEM)
        cv.set(8, y, STEM_DARK)
    cv.set(9, 13, LEAF)
    cv.set(10, 12, LEAF)
    # The head: yellow petals round a brown seed disc.
    cx, cy = 7.5, 5.5
    for y in range(0, 12):
        for x in range(1, 15):
            d = ((x - cx) ** 2 + (y - cy) ** 2) ** 0.5
            if d < 2.8:
                cv.set(x, y, vary((92, 58, 28) if (x + y) % 2 else (70, 44, 22), rnd, 0.1))
            elif d < 5.6 and not (d > 4.6 and (x + y) % 3 == 0):
                cv.set(x, y, vary((252, 200, 30), rnd, 0.08))
    return cv


def dead_bush(seed):
    rnd = random.Random(seed)
    cv = Canvas()
    brown, dark = (130, 92, 50), (96, 66, 36)

    def twig(x, y, dx, n):
        for _ in range(n):
            cv.set(x, y, brown if rnd.random() > 0.3 else dark)
            y -= 1
            if rnd.random() < 0.55:
                x += dx
            if y < 2:
                return

    for dx in (-1, 1):
        twig(7, 15, 0, 3)
        twig(7, 12, dx, 7)
        twig(7 + dx, 10, dx, 4)
        twig(7, 9, -dx, 4)
    return cv


def seagrass(seed):
    rnd = random.Random(seed)
    cv = Canvas()
    for x0 in [2, 4, 7, 9, 12, 14]:
        top = rnd.randint(1, 7)
        for y in range(15, top - 1, -1):
            sway = 1 if (y // 4 + x0) % 2 else 0
            t = (15 - y) / 15
            c = (int(30 + 40 * t), int(92 + 55 * t), int(34 + 24 * t))
            cv.set(x0 + sway, y, vary(c, rnd, 0.08))
    return cv


def kelp(seed, top):
    rnd = random.Random(seed)
    cv = Canvas()
    stalk, leaf = (70, 100, 30), (96, 140, 40)
    end = 4 if top else 0
    for y in range(end, 16):
        cv.set(7 + (1 if (y // 3) % 2 else 0), y, vary(stalk, rnd, 0.08))
    for y in range(end + 1, 16, 3):
        x = 7 + (1 if (y // 3) % 2 else 0)
        side = -1 if (y // 3) % 2 else 1
        for d in range(1, 4):
            cv.set(x + side * d, y - d // 2, vary(leaf, rnd, 0.1))
        for d in range(1, 3):
            cv.set(x - side * d, y + 1 - d // 2, vary(leaf, rnd, 0.1))
    if top:
        cv.set(7, 3, leaf)
        cv.set(8, 2, leaf)
    return cv


def main():
    os.makedirs(OUT, exist_ok=True)
    short_grass(1).save("short_grass")
    fern(2).save("fern")
    tall_grass(3, False).save("tall_grass_bottom")
    tall_grass(4, True).save("tall_grass_top")
    for n, kind in enumerate(["red", "yellow", "blue", "white", "purple"]):
        flower(10 + n, kind).save(kind + "_flower")
    sunflower(20, False).save("sunflower_bottom")
    sunflower(21, True).save("sunflower_top")
    dead_bush(30).save("dead_bush")
    seagrass(40).save("seagrass")
    kelp(50, False).save("kelp")
    kelp(51, True).save("kelp_top")


if __name__ == "__main__":
    main()

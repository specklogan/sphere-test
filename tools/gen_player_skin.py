#!/usr/bin/env python3
"""Generates textures/player/skin.png: the player's 64x64 skin, an original design (a wanderer in a green
tunic, brown trousers and boots) laid out in Minecraft's standard skin format, so any skin in that format can
replace it. Overlay regions (hat, jacket, sleeves, trouser legs) are left transparent.

    python3 tools/gen_player_skin.py
"""
import os
import random

from PIL import Image

W = H = 64
img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
px = img.load()
rng = random.Random(7)


def put(x, y, c, jitter=6):
    j = rng.randint(-jitter, jitter)
    px[x, y] = (max(0, min(255, c[0] + j)), max(0, min(255, c[1] + j)), max(0, min(255, c[2] + j)), 255)


def box_faces(u, v, w, h, d):
    """Texture rectangles (x, y, width, height) of a box's faces in the standard layout."""
    return {
        "top": (u + d, v, w, d),
        "bottom": (u + d + w, v, w, d),
        "right": (u, v + d, d, h),
        "front": (u + d, v + d, w, h),
        "left": (u + d + w, v + d, d, h),
        "back": (u + 2 * d + w, v + d, w, h),
    }


def fill(rect, colour_at, jitter=6):
    x0, y0, w, h = rect
    for y in range(h):
        for x in range(w):
            put(x0 + x, y0 + y, colour_at(x, y, w, h), jitter)


SKIN = (214, 160, 118)
SKIN_SHADE = (190, 136, 98)
HAIR = (74, 50, 32)
HAIR_DARK = (58, 38, 24)
EYE_WHITE = (236, 236, 232)
IRIS = (62, 98, 60)
BROW = (64, 42, 28)
MOUTH = (150, 84, 70)
TUNIC = (64, 112, 62)
TUNIC_DARK = (48, 86, 48)
TRIM = (178, 150, 84)
BELT = (92, 58, 32)
BUCKLE = (196, 176, 98)
TROUSERS = (110, 82, 56)
TROUSERS_DARK = (92, 68, 46)
BOOT = (60, 42, 30)
BOOT_SOLE = (40, 30, 22)


# ---- Head (0, 0, 8x8x8) ----
head = box_faces(0, 0, 8, 8, 8)
fill(head["top"], lambda x, y, w, h: HAIR if (x + y) % 3 else HAIR_DARK)
fill(head["bottom"], lambda x, y, w, h: SKIN_SHADE)
fill(head["back"], lambda x, y, w, h: HAIR if y < 7 or (x + y) % 2 else HAIR_DARK)


def side_head(x, y, w, h):
    # Hair down the side, an ear-level patch of skin towards the face.
    if y < 2:
        return HAIR
    if y < 6 and x >= 5:  # right side: the face end is at higher x... both sides handled by caller
        return SKIN
    return HAIR if (x + y) % 4 else HAIR_DARK


def right_head(x, y, w, h):  # face end is the right edge (x = w - 1)
    if y < 2 or x < 3:
        return HAIR if (x * 3 + y) % 5 else HAIR_DARK
    return SKIN if y < 7 else SKIN_SHADE


def left_head(x, y, w, h):  # face end is the left edge (x = 0)
    return right_head(w - 1 - x, y, w, h)


fill(head["right"], right_head)
fill(head["left"], left_head)


def face(x, y, w, h):
    if y == 0 or (y == 1 and x not in (3, 4)) or (y == 2 and x in (0, 7)):
        return HAIR if (x + y) % 3 else HAIR_DARK  # fringe
    if y == 3 and x in (1, 2, 5, 6):
        return BROW
    if y == 4:
        if x in (1, 6):
            return EYE_WHITE
        if x in (2, 5):
            return IRIS
    if y == 5 and x in (3, 4):
        return SKIN_SHADE  # nose
    if y == 6 and 2 <= x <= 5:
        return MOUTH if x in (3, 4) else SKIN_SHADE
    if y == 7:
        return SKIN_SHADE  # chin
    return SKIN


fill(head["front"], face, jitter=3)

# ---- Body (16, 16, 8x12x4) ----
body = box_faces(16, 16, 8, 12, 4)


def tunic_front(x, y, w, h):
    if y == 0 and 2 <= x <= 5:
        return SKIN_SHADE  # neck
    if (y == 1 and x in (3, 4)) or (y == 2 and x in (3, 4)):
        return SKIN if y == 1 else TRIM  # V collar
    if y == 0 or (y == 1 and x in (2, 5)):
        return TRIM
    if y in (9, 10):
        return BUCKLE if x in (3, 4) and y == 9 or x in (3, 4) and y == 10 else BELT
    if y == 11:
        return TUNIC_DARK
    return TUNIC if (x + 2 * y) % 7 else TUNIC_DARK


def tunic_plain(x, y, w, h):
    if y == 0:
        return TRIM
    if y in (9, 10):
        return BELT
    if y == 11:
        return TUNIC_DARK
    return TUNIC if (x + 2 * y) % 7 else TUNIC_DARK


fill(body["front"], tunic_front, jitter=4)
for f in ("back", "right", "left"):
    fill(body[f], tunic_plain, jitter=4)
fill(body["top"], lambda x, y, w, h: TRIM)
fill(body["bottom"], lambda x, y, w, h: TUNIC_DARK)


# ---- Arms (right 40,16; left 32,48; 4x12x4) ----
def arm(x, y, w, h):
    if y < 4:
        return TUNIC if (x + y) % 5 else TUNIC_DARK  # short sleeve
    if y == 4:
        return TRIM
    return SKIN if y < 11 else SKIN_SHADE


for u, v in ((40, 16), (32, 48)):
    a = box_faces(u, v, 4, 12, 4)
    for f in ("front", "back", "right", "left"):
        fill(a[f], arm, jitter=4)
    fill(a["top"], lambda x, y, w, h: TUNIC)
    fill(a["bottom"], lambda x, y, w, h: SKIN_SHADE)


# ---- Legs (right 0,16; left 16,48; 4x12x4) ----
def leg(x, y, w, h):
    if y >= 11:
        return BOOT_SOLE
    if y >= 8:
        return BOOT
    return TROUSERS if (2 * x + y) % 6 else TROUSERS_DARK


for u, v in ((0, 16), (16, 48)):
    l = box_faces(u, v, 4, 12, 4)
    for f in ("front", "back", "right", "left"):
        fill(l[f], leg, jitter=4)
    fill(l["top"], lambda x, y, w, h: TROUSERS)
    fill(l["bottom"], lambda x, y, w, h: BOOT_SOLE)

out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "textures", "player", "skin.png")
os.makedirs(os.path.dirname(out), exist_ok=True)
img.save(out)
print("wrote", os.path.normpath(out))

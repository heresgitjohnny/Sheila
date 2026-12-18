#!/usr/bin/env python3
"""Turns sheila.png into main/sheila_art.c: the picture, plus small pieces that replace parts of it
(mouth shapes, closed eyes, a waving hand).   pip install numpy opencv-python-headless

  python make_sheila.py [--sheet preview.png]

The positions below belong to this 170 x 170 picture. A different picture needs new ones."""
import argparse
from pathlib import Path

import cv2
import numpy as np

HERE = Path(__file__).resolve().parent
S = 16                                  # pieces are drawn this many times larger, then reduced
CORNER, BACKGROUND = 14, (0x10, 0x16, 0x1D)  # rounded corners, in the screen's background colour
MOUTH = (76, 57, 34, 34)                # x, y, width, height of each piece
EYES = (72, 43, 36, 14)
HAND = (2, 60, 48, 54)
# How far the jaw drops, half the mouth's width, and how open it is. Shape 0 is the original smile.
SHAPES = [None, (0.5, 7.2, 3.6), (1.3, 7.0, 5.6), (2.4, 7.0, 8.0), (1.4, 4.6, 6.6)]
WAVE = [-7, -14, 5]                     # degrees
TILT, MIDDLE = np.radians(-9.6), np.array([91.7, 63.6])


def warp(image, map_x, map_y):
    return cv2.remap(image, map_x.astype(np.float32), map_y.astype(np.float32), cv2.INTER_CUBIC)


def step(t):
    t = np.clip(t, 0, 1)
    return t * t * (3 - 2 * t)


class Canvas:
    """The whole picture, with a part of it enlarged for drawing on."""
    def __init__(self, image, rect):
        self.image, self.rect = image.copy(), rect
        x, y, w, h = rect
        self.big = cv2.resize(image[y:y + h, x:x + w], (w * S, h * S), interpolation=cv2.INTER_CUBIC)
        self.mask = np.zeros((h * S, w * S), np.uint8)

    def shape(self, points, colour, soft=0.0):
        points = (np.asarray(points) - self.rect[:2]) * S
        m = np.zeros(self.mask.shape, np.uint8)
        cv2.fillPoly(m, [np.round(points).astype(np.int32)], 255)
        if soft:
            m = cv2.GaussianBlur(m, (0, 0), soft * S)
        self.mask = np.maximum(self.mask, m)
        a = m[..., None] / 255
        self.big = (self.big * (1 - a) + np.array(colour) * a).astype(np.uint8)

    def result(self):
        x, y, w, h = self.rect
        small = cv2.resize(self.big, (w, h), interpolation=cv2.INTER_AREA).astype(float)
        a = cv2.resize(self.mask, (w, h), interpolation=cv2.INTER_AREA)[..., None] / 255
        a = np.clip(a * 4, 0, 1)        # anything touched is taken from the drawing
        part = self.image[y:y + h, x:x + w]
        self.image[y:y + h, x:x + w] = np.round(part * (1 - a) + small * a).astype(np.uint8)
        return self.image


def curve(half, left, depth, right=None):
    """Points from one corner of the mouth to the other, sagging by depth, tilted with her head."""
    t = np.linspace(-1, 1, 60)
    y = depth * (1 - np.abs(t) ** 2.2) + left
    c, s = np.cos(TILT), np.sin(TILT)
    return np.stack([t * half * c - y * s, t * half * s + y * c], 1) + MIDDLE


def without_mouth(image):
    mask = np.zeros(image.shape[:2], np.uint8)
    points = np.concatenate([curve(10.9, -0.9, -2.2), curve(10.6, 0.4, 7.0)[::-1]])
    cv2.fillPoly(mask, [np.round(points).astype(np.int32)], 255)
    for corner in ((82, 63), (83, 63), (101, 60)):  # the creases at each end of the smile
        cv2.circle(mask, corner, 2, 255, -1)
    skin = cv2.inpaint(image, mask, 5, cv2.INPAINT_TELEA)
    soft = cv2.GaussianBlur(skin, (0, 0), 2)
    return np.where(mask[..., None] > 0, soft, skin)


def talking(image, shape):
    drop, half, opening = shape
    bare = without_mouth(image)
    y, x = np.mgrid[0:170, 0:170].astype(float)
    down = step((y - 64) / 7) * (1 - step((y - 77) / 12)) * np.exp(-((x - 92.5) / 9.5) ** 4)
    bare = warp(bare, x, y - drop * down)
    c = Canvas(bare, MOUTH)
    lip, lower, dark, teeth, tongue = (176, 66, 44), (205, 92, 70), (84, 22, 20), (252, 250, 246), (214, 98, 88)
    top = 0.3                           # the upper lip's line barely moves; the jaw does the work
    c.shape(np.concatenate([curve(half + 1.0, 0, -1.7), curve(half + 1.0, 0, opening + 2.3)[::-1]]), lower)
    c.shape(np.concatenate([curve(half + 1.0, 0, -1.7), curve(half + 0.6, 0, top + 0.4)[::-1]]), lip)
    c.shape(np.concatenate([curve(half, 0, top), curve(half, 0, opening)[::-1]]), dark)
    if opening > 5:
        c.shape(np.concatenate([curve(half * 0.62, 0.6, opening - 2.3), curve(half * 0.62, 0.2, opening - 0.5)[::-1]]), tongue)
    c.shape(np.concatenate([curve(half * 0.9, 0.1, top), curve(half * 0.86, 0.3, min(opening - 0.9, 2.5))[::-1]]), teeth)
    return c.result()


def blinking(image):
    c = Canvas(image, EYES)
    for (x0, y0), (x1, y1), skin in (((73.6, 52.4), (85.6, 52.2), (236, 152, 84)), ((94.6, 50.4), (104.6, 45.6), (236, 150, 82))):
        t = np.linspace(0, 1, 40)[:, None]
        line = np.array([x0, y0]) * (1 - t) + np.array([x1, y1]) * t
        arch = np.sin(np.pi * t)
        up, down = np.array([[0, -1.0]]), np.array([[0, 1.0]])
        c.shape(np.concatenate([line + up * arch * 4.6, (line + down * arch * 3.4)[::-1]]), skin, 0.25)
        c.shape(np.concatenate([line + down * arch * 1.1, (line + down * arch * 2.3 + [0, 0.15])[::-1]]), (38, 18, 12))
        crease = line * 0.92 + line.mean(0) * 0.08
        c.shape(np.concatenate([crease + up * arch * 2.2, (crease + up * arch * 1.8)[::-1]]), (196, 112, 58))
    return c.result()


def waving(image, degrees):
    """Bends the forearm: still at the sleeve, fully turned at the hand."""
    y, x = np.mgrid[0:170, 0:170].astype(float)
    # Find the hand by its skin colour, then add its dark outline.
    p = image.astype(int)
    skin = ((p[..., 0] > 190) & (p[..., 0] - p[..., 2] > 70) & (x < 47) & (y > 60) & (y < 120)).astype(np.uint8)
    _, parts = cv2.connectedComponents(skin)
    hand = (parts == parts[95, 35]).astype(np.uint8)
    hand = cv2.morphologyEx(hand, cv2.MORPH_CLOSE, np.ones((3, 3), np.uint8))
    hand = cv2.dilate(hand, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (5, 5)))
    hand[(y > 98) & (x > 43)] = 0       # leave the shirt alone
    sky = np.broadcast_to(image[2, 2], image.shape)
    behind = np.where(hand[..., None] > 0, sky, image)
    px, py = 36.0, 112.0
    a = -np.radians(degrees) * step((112 - y) / 22)
    dx, dy = x - px, y - py
    sx, sy = px + dx * np.cos(a) - dy * np.sin(a), py + dx * np.sin(a) + dy * np.cos(a)
    alpha = np.clip(warp(hand.astype(np.float32), sx, sy), 0, 1)[..., None]
    alone = np.where(hand[..., None] > 0, image, sky)
    moved = warp(alone, sx, sy)
    out = np.round(moved * alpha + behind * (1 - alpha)).astype(np.uint8)
    out[112:] = image[112:]
    return out


def round_corners(image):
    big = np.zeros((170 * 8, 170 * 8), np.uint8)
    r = CORNER * 8
    cv2.rectangle(big, (r, 0), (170 * 8 - r, 170 * 8), 255, -1)
    cv2.rectangle(big, (0, r), (170 * 8, 170 * 8 - r), 255, -1)
    for cx in (r, 170 * 8 - r):
        for cy in (r, 170 * 8 - r):
            cv2.circle(big, (cx, cy), r, 255, -1)
    a = cv2.resize(big, (170, 170), interpolation=cv2.INTER_AREA)[..., None] / 255
    return np.round(image * a + np.array(BACKGROUND) * (1 - a)).astype(np.uint8)


def c_array(name, image, rect=(0, 0, 170, 170)):
    x, y, w, h = rect
    p = image[y:y + h, x:x + w].astype(int)
    v = ((p[..., 0] * 31 + 127) // 255 << 11 | (p[..., 1] * 63 + 127) // 255 << 5 | (p[..., 2] * 31 + 127) // 255).ravel()
    rows = "\n".join("    " + ",".join(f"0x{n:04x}" for n in v[i:i + 16]) + "," for i in range(0, len(v), 16))
    return (f"static const uint16_t {name}_pixels[] = {{\n{rows}\n}};\n"
            f"#define {name}_image {{.header = {{.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, "
            f".w = {w}, .h = {h}, .stride = {w * 2}}}, .data_size = {w * h * 2}, .data = (const uint8_t *){name}_pixels}}\n")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sheet", help="also save every version side by side")
    args = parser.parse_args()
    image = cv2.cvtColor(cv2.imread(str(HERE / "sheila.png")), cv2.COLOR_BGR2RGB)
    assert image.shape == (170, 170, 3), "sheila.png must be 170 x 170"
    sets = {"mouth": (MOUTH, [image if s is None else talking(image, s) for s in SHAPES]),
            "eyes": (EYES, [image, blinking(image)]),
            "hand": (HAND, [image] + [waving(image, d) for d in WAVE])}
    out = ["// Made by art/make_sheila.py from art/sheila.png. Don't edit.\n#include \"sheila_art.h\"\n",
           c_array("whole", round_corners(image)), "const lv_image_dsc_t sheila_picture = whole_image;\n"]
    for name, (rect, images) in sets.items():
        for i, version in enumerate(images):
            out.append(c_array(f"{name}{i}", version, rect))
        out.append(f"const lv_image_dsc_t sheila_{name}[] = {{{', '.join(f'{name}{i}_image' for i in range(len(images)))}}};\n")
    (HERE.parent / "main/sheila_art.c").write_text("\n".join(out))
    header = ["// Made by art/make_sheila.py from art/sheila.png. Don't edit.\n#pragma once\n#include \"lvgl.h\"\n",
              "#define SHEILA_SIZE 170", "extern const lv_image_dsc_t sheila_picture;"]
    for name, (rect, images) in sets.items():
        header += [f"#define SHEILA_{name.upper()}_X {rect[0]}", f"#define SHEILA_{name.upper()}_Y {rect[1]}",
                   f"extern const lv_image_dsc_t sheila_{name}[{len(images)}];"]
    (HERE.parent / "main/sheila_art.h").write_text("\n".join(header) + "\n")
    if args.sheet:
        every = [round_corners(i) for _, images in sets.values() for i in images]
        cv2.imwrite(args.sheet, cv2.cvtColor(np.hstack(every), cv2.COLOR_RGB2BGR))


if __name__ == "__main__":
    main()

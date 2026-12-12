#!/usr/bin/env python3
# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
"""Draws the Farplay icon and writes it in every format the platforms want.

Run from the repository root:  python3 tools/make_icons.py   (needs Pillow)
"""
import json
import math
import os

from PIL import Image, ImageDraw

SS = 4  # supersampling factor
SIZE = 1024


def lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))


def background(size):
    top, bottom = (58, 122, 254), (22, 42, 120)
    img = Image.new("RGB", (size, size))
    px = img.load()
    for y in range(size):
        for x in range(size):
            t = (x * 0.35 + y * 0.65) / size
            px[x, y] = lerp(top, bottom, min(1.0, max(0.0, t)))
    return img


def glyph(size):
    """A play triangle sending out two arcs: play, from far away."""
    s = size * SS
    layer = Image.new("L", (s, s), 0)
    d = ImageDraw.Draw(layer)
    cx, cy = s * 0.40, s * 0.50
    r = s * 0.20
    pts = [(cx + r * math.cos(a), cy + r * math.sin(a)) for a in (0, 2 * math.pi / 3, 4 * math.pi / 3)]
    d.polygon(pts, fill=255)
    # round the triangle's corners
    w = int(s * 0.05)
    d.line(pts + [pts[0], pts[1]], fill=255, width=w, joint="curve")
    for i, radius in enumerate((0.34, 0.47)):
        rr = s * radius
        box = [cx - rr, cy - rr, cx + rr, cy + rr]
        width = int(s * 0.055)
        d.arc(box, -38, 38, fill=255 if i == 0 else 190, width=width)
        for a in (-38, 38):
            ex = cx + (rr - width / 2) * math.cos(math.radians(a))
            ey = cy + (rr - width / 2) * math.sin(math.radians(a))
            d.ellipse([ex - width / 2, ey - width / 2, ex + width / 2, ey + width / 2], fill=255 if i == 0 else 190)
    return layer.resize((size, size), Image.LANCZOS)


def square_icon(size=SIZE):
    img = background(size)
    white = Image.new("RGB", (size, size), (255, 255, 255))
    img.paste(white, (0, 0), glyph(size))
    return img


def rounded(img, radius_fraction=0.225):
    size = img.size[0]
    mask = Image.new("L", (size * SS, size * SS), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, size * SS - 1, size * SS - 1], radius=int(size * SS * radius_fraction), fill=255)
    out = img.convert("RGBA")
    out.putalpha(mask.resize((size, size), Image.LANCZOS))
    return out


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    square = square_icon()
    round_icon = rounded(square)

    os.makedirs(os.path.join(root, "assets", "icon"), exist_ok=True)
    round_icon.save(os.path.join(root, "assets", "icon", "farplay-1024.png"), optimize=True)
    round_icon.resize((256, 256), Image.LANCZOS).save(os.path.join(root, "assets", "icon", "farplay-256.png"), optimize=True)

    # Windows
    round_icon.save(os.path.join(root, "platform", "windows", "farplay.ico"),
                    sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])

    # macOS (with the margin macOS icons carry)
    mac = Image.new("RGBA", (1024, 1024), (0, 0, 0, 0))
    mac.paste(round_icon.resize((824, 824), Image.LANCZOS), (100, 100))
    mac.save(os.path.join(root, "platform", "macos", "Farplay.icns"))

    # iOS: one opaque square, the system rounds it
    ios_dir = os.path.join(root, "platform", "ios", "Assets.xcassets", "AppIcon.appiconset")
    os.makedirs(ios_dir, exist_ok=True)
    square.save(os.path.join(ios_dir, "icon-1024.png"), optimize=True)
    with open(os.path.join(ios_dir, "Contents.json"), "w") as f:
        json.dump({"images": [{"filename": "icon-1024.png", "idiom": "universal", "platform": "ios", "size": "1024x1024"}],
                   "info": {"author": "xcode", "version": 1}}, f, indent=2)
        f.write("\n")
    with open(os.path.join(os.path.dirname(ios_dir), "Contents.json"), "w") as f:
        json.dump({"info": {"author": "xcode", "version": 1}}, f, indent=2)
        f.write("\n")

    # Android launcher icons
    res = os.path.join(root, "platform", "android", "app", "src", "main", "res")
    for density, px in (("mdpi", 48), ("hdpi", 72), ("xhdpi", 96), ("xxhdpi", 144), ("xxxhdpi", 192)):
        out_dir = os.path.join(res, "mipmap-" + density)
        os.makedirs(out_dir, exist_ok=True)
        round_icon.resize((px, px), Image.LANCZOS).save(os.path.join(out_dir, "ic_launcher.png"), optimize=True)


if __name__ == "__main__":
    main()

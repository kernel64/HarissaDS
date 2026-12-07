#!/usr/bin/env python3
"""HarissaDS - placeholder title icon (platform/xbox360/title/art/icon.png,
64 x 64, embedded in the XEX's SPA as X_IMAGEID_GAME). Original drawing: two
stacked screens on the UI's dark background with its red-orange accent. The
final art (pepper logo and wordmark, as in HarissaCube's gen_title_art.py)
comes with the front end in phase 6.

Needs Pillow:  python tools/gen_title_icon.py
"""
import os

from PIL import Image, ImageDraw

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
OUT = os.path.join(ROOT, "platform", "xbox360", "title", "art", "icon.png")

BG = (22, 22, 28, 255)
ACCENT = (232, 72, 40, 255)
SCREEN = (245, 240, 235, 255)


def main():
    img = Image.new("RGBA", (64, 64), BG)
    d = ImageDraw.Draw(img)
    # the console body, then the two screens (top, bottom)
    d.rounded_rectangle((12, 4, 52, 60), radius=6, fill=ACCENT)
    d.rectangle((17, 9, 47, 30), fill=SCREEN)
    d.rectangle((17, 35, 47, 55), fill=SCREEN)
    d.line((12, 32, 52, 32), fill=BG, width=2)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    img.save(OUT)
    print("wrote", OUT)


if __name__ == "__main__":
    main()

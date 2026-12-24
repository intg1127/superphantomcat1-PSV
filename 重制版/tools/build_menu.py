# -*- coding: utf-8 -*-
"""Build the level-select menu atlas from ORIGINAL UI assets.

Atlas 512x128 RGBA (raw):
  (0,0)     btn_level_normal 110x110
  (112,0)   btn_level_now    110x110
  (224,0)   btn_level_lock   110x110
  (336,0)   number "1" slot 88x110  (rendered with original pxll.ttf)
  (424,0)   number "2" slot 88x110
"""
import os
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RES = os.path.join(os.path.dirname(ROOT), "旧移植", "dist", "ux0_data", "supercat", "assets", "res")
DATA = os.path.join(ROOT, "data")

AW, AH = 512, 128
atlas = Image.new("RGBA", (AW, AH), (0, 0, 0, 0))
for i, n in enumerate(("btn_level_normal", "btn_level_now", "btn_level_lock")):
    im = Image.open(os.path.join(RES, n + ".png")).convert("RGBA")
    assert im.size == (110, 110), (n, im.size)
    atlas.alpha_composite(im, (i * 112, 0))

font = ImageFont.truetype(os.path.join(RES, "pxll.ttf"), 64)
for k, ch in enumerate(("1", "2")):
    slot = Image.new("RGBA", (88, 110), (0, 0, 0, 0))
    d = ImageDraw.Draw(slot)
    bb = d.textbbox((0, 0), ch, font=font)
    w = bb[2] - bb[0]; h = bb[3] - bb[1]
    d.text(((88 - w) // 2 - bb[0], (110 - h) // 2 - bb[1]), ch, font=font, fill=(255, 255, 255, 255))
    atlas.alpha_composite(slot, (336 + k * 88, 0))

atlas.save(os.path.join(DATA, "menu_atlas.png"))
open(os.path.join(DATA, "menu_atlas.rgba"), "wb").write(atlas.tobytes())
print("menu atlas", atlas.size, "bytes", len(atlas.tobytes()))

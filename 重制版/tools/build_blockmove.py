# -*- coding: utf-8 -*-
"""block_move_1..6.png -> data/blockmove.rgba (384x64, six 64x64 tiles)."""
import os
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RES = os.path.join(os.path.dirname(ROOT), "旧移植", "dist", "ux0_data", "supercat", "assets", "res")
DATA = os.path.join(ROOT, "data")

im = Image.new("RGBA", (384, 64), (0, 0, 0, 0))
for i in range(6):
    t = Image.open(os.path.join(RES, "block_move_%d.png" % (i + 1))).convert("RGBA")
    assert t.size == (64, 64)
    im.alpha_composite(t, (i * 64, 0))
open(os.path.join(DATA, "blockmove.rgba"), "wb").write(im.tobytes())
im.save(os.path.join(DATA, "blockmove.png"))
print("blockmove atlas ok")

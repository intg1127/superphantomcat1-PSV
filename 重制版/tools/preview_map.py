# -*- coding: utf-8 -*-
"""Preview a TMX map with the chosen layers (for choosing which layers to render)."""
import os, sys, re, zlib, base64, struct, collections
import xml.etree.ElementTree as ET
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RES = os.path.join(os.path.dirname(ROOT), "旧移植", "dist", "ux0_data", "supercat", "assets", "res")
DATA = os.path.join(ROOT, "data")


def decode(el):
    d = el.find("data")
    raw = base64.b64decode((d.text or "").strip())
    if raw[:1] == b"x":
        raw = zlib.decompress(raw)
    elif raw[:2] == b"\x1f\x8b":
        raw = zlib.decompress(raw, 16 + zlib.MAX_WBITS)
    n = len(raw) // 4
    return list(struct.unpack("<%dI" % n, raw[: n * 4]))


name = sys.argv[1]
layers_wanted = sys.argv[2:] if len(sys.argv) > 2 else None
root = ET.parse(os.path.join(RES, name + ".tmx")).getroot()
W = int(root.attrib["width"]); H = int(root.attrib["height"])
ts = next(root.iter("tileset"))
img = next(ts.iter("image")).attrib["source"]
tsim = Image.open(os.path.join(RES, img)).convert("RGBA")
print("map", name, W, H, "tileset", img, tsim.size)
layers = [(el.attrib["name"], decode(el)) for el in root.iter("layer")]
for n, t in layers:
    c = collections.Counter(v for v in t if v)
    print("  layer %-14s nonempty %5d distinct %3d top %s" % (n, sum(c.values()), len(c), c.most_common(5)))
out = Image.new("RGBA", (W * 64, H * 64), (32, 48, 64, 255))
for n, t in layers:
    if layers_wanted and n not in layers_wanted:
        continue
    for i, g in enumerate(t):
        if not g:
            continue
        gid = g - 1
        sx = (gid % 10) * 70; sy = (gid // 10) * 70
        if sy + 70 > tsim.height:
            continue
        tile = tsim.crop((sx, sy, sx + 70, sy + 70))
        tx = i % W; ty = i // W
        out.alpha_composite(tile, (tx * 64 - 3, ty * 64 + 3))
out.save(os.path.join(DATA, "_preview_" + name + ".png"))
# smaller copy for viewing
out.resize((W * 64 // 3, H * 64 // 3)).save(os.path.join(DATA, "_preview_" + name + "_small.png"))
print("saved preview", out.size)

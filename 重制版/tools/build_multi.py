# -*- coding: utf-8 -*-
"""Build multiple original TMX levels into the GXM demo's flat asset format.

Outputs into ../data/:
  level{idx}.bin    SCLV pack (same format as build_level.py's level0.bin)
  tiles{idx}.rgba   tileset RGBA padded to 1024 wide (GXM linear pitch alignment)
  bg{idx}.rgba      level background (props bg=...) padded to 1152 wide
"""
import os, sys, re, zlib, base64, struct
import xml.etree.ElementTree as ET
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RES = os.path.join(os.path.dirname(ROOT), "旧移植", "dist", "ux0_data", "supercat", "assets", "res")
DATA = os.path.join(ROOT, "data")

LEVELS = ["map101"]


def decode(el):
    d = el.find("data")
    raw = base64.b64decode((d.text or "").strip())
    if raw[:1] == b"x":
        raw = zlib.decompress(raw)
    elif raw[:2] == b"\x1f\x8b":
        raw = zlib.decompress(raw, 16 + zlib.MAX_WBITS)
    n = len(raw) // 4
    return list(struct.unpack("<%dI" % n, raw[: n * 4]))


def pad_rgba(im, width_pad):
    if im.width == width_pad:
        return im
    out = Image.new("RGBA", (width_pad, im.height), (0, 0, 0, 0))
    out.paste(im, (0, 0))
    return out


def build(idx, name):
    root = ET.parse(os.path.join(RES, name + ".tmx")).getroot()
    W = int(root.attrib["width"]); H = int(root.attrib["height"])
    tw = int(root.attrib["tilewidth"]); th = int(root.attrib["tileheight"])
    layers = [(el.attrib["name"], decode(el)) for el in root.iter("layer")]
    objects = []
    for og in root.iter("objectgroup"):
        for o in og.findall("object"):
            typ = o.attrib.get("type", "")
            x = int(float(o.attrib.get("x", 0))); y = int(float(o.attrib.get("y", 0)))
            w = int(float(o.attrib.get("width", 0))); h = int(float(o.attrib.get("height", 0)))
            nm = o.attrib.get("name", "")
            objects.append((typ, x, y, w, h, nm))
    buf = bytearray()
    buf += b"SCLV" + struct.pack("<IIIII", 1, W, H, tw, th)
    buf += struct.pack("<I", len(layers))
    for n, tiles in layers:
        nb = n.encode("utf-8")
        buf += struct.pack("<I", len(nb)) + nb + struct.pack("<I", len(tiles))
        buf += struct.pack("<%dH" % len(tiles), *[min(v, 65535) for v in tiles])
    buf += struct.pack("<I", len(objects))
    for typ, x, y, w, h, nm in objects:
        tb = typ.encode("utf-8"); nb = nm.encode("utf-8")
        buf += struct.pack("<I", len(tb)) + tb + struct.pack("<iiii", x, y, w, h) + struct.pack("<I", len(nb)) + nb
    open(os.path.join(DATA, "level%d.bin" % idx), "wb").write(buf)

    ts = next(root.iter("tileset"))
    src = next(ts.iter("image")).attrib["source"]
    tim = Image.open(os.path.join(RES, src)).convert("RGBA")
    tw_pad = max(1024, (tim.width + 63) // 64 * 64)
    open(os.path.join(DATA, "tiles%d.rgba" % idx), "wb").write(pad_rgba(tim, tw_pad).tobytes())
    props = {e.attrib.get("name"): e.attrib.get("value") for e in root.find("properties") or []}
    bg = props.get("bg", "lyBG5_1")
    bim = Image.open(os.path.join(RES, bg + ".png")).convert("RGBA")
    bw_pad = (bim.width + 63) // 64 * 64
    open(os.path.join(DATA, "bg%d.rgba" % idx), "wb").write(pad_rgba(bim, bw_pad).tobytes())
    print(idx, name, "%dx%d" % (W, H), "layers", [n for n, _ in layers],
          "objects", len(objects), "tileset", src, tim.size, "->", tw_pad,
          "bg", bg, bim.size, "->", bw_pad, "bytes", len(buf))


for i, nm in enumerate(LEVELS if len(sys.argv) < 2 else sys.argv[1:]):
    build(i, nm)

# -*- coding: utf-8 -*-
"""Quick probe of original TMX maps: tileset, bg, layer/object stats."""
import os, sys, re, zlib, base64, struct
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RES = os.path.join(os.path.dirname(ROOT), "旧移植", "dist", "ux0_data", "supercat", "assets", "res")


def decode(el):
    d = el.find("data")
    raw = base64.b64decode((d.text or "").strip())
    if raw[:1] == b"x":
        raw = zlib.decompress(raw)
    elif raw[:2] == b"\x1f\x8b":
        raw = zlib.decompress(raw, 16 + zlib.MAX_WBITS)
    n = len(raw) // 4
    return list(struct.unpack("<%dI" % n, raw[: n * 4]))


for name in sys.argv[1:]:
    root = ET.parse(os.path.join(RES, name + ".tmx")).getroot()
    props = {e.attrib.get("name"): e.attrib.get("value") for e in root.find("properties") or []}
    ts = next(root.iter("tileset"))
    img = next(ts.iter("image"))
    oel = next(ts.iter("tileoffset"), None)
    print("==", name, root.attrib.get("width"), root.attrib.get("height"),
          "ts=", ts.attrib.get("source") or ts.attrib.get("name"), img.attrib.get("source"), img.attrib.get("width"), img.attrib.get("height"),
          "off=", (oel.attrib if oel is not None else None), "bg=", props.get("bg"))
    ly = [(el.attrib["name"], sum(1 for v in decode(el) if v)) for el in root.iter("layer")]
    print("   layers:", ly)
    cnt = {}
    for og in root.iter("objectgroup"):
        for o in og.findall("object"):
            t = o.attrib.get("type", "")
            cnt[t] = cnt.get(t, 0) + 1
    print("   objects:", cnt)

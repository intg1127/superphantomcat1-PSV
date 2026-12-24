# -*- coding: utf-8 -*-
"""Analyse a TMX level: decode layers (base64 + gzip), show non-empty tile
count and object groups.  Usage: python tmx_info.py <file.tmx>"""
import sys, re, gzip, base64, struct
import xml.etree.ElementTree as ET


def b64_decode(data):
    import zlib
    raw = base64.b64decode((data or "").strip())
    if raw[:1] == b"x":
        raw = zlib.decompress(raw)
    elif raw[:2] == b"\x1f\x8b":
        raw = gzip.decompress(raw)
    n4 = len(raw) // 4
    return list(struct.unpack("<%dI" % n4, raw[: n4 * 4]))


def main(path):
    root = ET.parse(path).getroot()
    print("map", root.attrib.get("width"), root.attrib.get("height"),
          "tile", root.attrib.get("tilewidth"), root.attrib.get("tileheight"))
    for ts in root.iter("tileset"):
        img = ts.find("image")
        print("tileset", ts.attrib.get("name"), ts.attrib.get("firstgid"),
              "tile", ts.attrib.get("tilewidth"), ts.attrib.get("tileheight"),
              "img", img.attrib.get("source") if img is not None else None)

    def walk(el, depth=0):
        tag = el.tag
        if tag == "layer":
            data = el.find("data")
            n = 0
            if data is not None and data.text:
                raw = base64.b64decode((data.text or "").strip())
                if raw[:1] == b"\x78":
                    import zlib as _z
                    raw = _z.decompress(raw)
                elif raw[:2] == b"\x1f\x8b":
                    raw = gzip.decompress(raw)
                n4 = len(raw) // 4
                vals = struct.unpack("<%dI" % n4, raw[: n4 * 4]) if n4 else ()
                n = sum(1 for v in vals if v)
                print("  " * depth + "layer %-20s nonempty=%d/%d rawlen=%d" % (el.attrib.get("name"), n, len(vals), len(raw)))
        elif tag == "objectgroup":
            print("  " * depth + "objectgroup %s" % el.attrib.get("name"))
            types = {}
            for o in el.findall("object"):
                t = o.attrib.get("type", "") or "(none)"
                types[t] = types.get(t, 0) + 1
            print("  " * depth + "   " + str(types))
            if depth == 0 and "objConfig" in el.attrib.get("name", ""):
                for o in el.findall("object")[:8]:
                    print("    ", {k: v for k, v in o.attrib.items() if k != "name"})
        for ch in el:
            walk(ch, depth)

    walk(root)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "map243.tmx")

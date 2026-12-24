"""
make_bubble.py -- build the Vita "bubble" (LiveArea) assets for SuperCat.

    python m0/make_bubble.py --image <1:1 jpg/png> [--title "超级幻影猫"]

Produces:
    m0/sce_sys/icon0.png                     128x128  (bubble icon)
    m0/sce_sys/pic0.png                      960x544  (start screen)
    m0/sce_sys/livearea/contents/bg.png      840x500  (LiveArea background)
    m0/sce_sys/livearea/contents/startup.png 280x158  (start button image)
    m0/sce_sys/livearea/contents/template.xml
and rewrites m0/param.sfo with the given TITLE (UTF-8, so Chinese works).
"""

import argparse
import io
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
M0 = os.path.join(ROOT, "m0")
SCE_SYS = os.path.join(M0, "sce_sys")
LA = os.path.join(SCE_SYS, "livearea", "contents")

SFO_MAGIC = 0x46535000
SFO_VERSION = 0x00000101


def read_sfo(path):
    d = open(path, "rb").read()
    magic, version, key_off, data_off, count = struct.unpack_from("<IIIII", d, 0)
    if magic != SFO_MAGIC:
        raise SystemExit("not an SFO file: %s" % path)
    out = []
    for i in range(count):
        o = 20 + i * 16
        koff, fmt, dlen, dmax, doff = struct.unpack_from("<HHIII", d, o)
        end = d.index(b"\0", key_off + koff)
        key = d[key_off + koff:end].decode("utf-8", "replace")
        raw = d[data_off + doff: data_off + doff + dlen]
        out.append([key, fmt, dmax, raw])
    return out


def write_sfo(path, entries):
    key_blob = b""
    key_offsets = []
    for key, fmt, dmax, raw in entries:
        key_offsets.append(len(key_blob))
        key_blob += key.encode("utf-8") + b"\0"
    while len(key_blob) % 4:
        key_blob += b"\0"

    data_blob = b""
    data_offsets = []
    for key, fmt, dmax, raw in entries:
        data_offsets.append(len(data_blob))
        data_blob += raw
        while len(data_blob) % 4:
            data_blob += b"\0"

    n = len(entries)
    header = 20 + n * 16
    key_off = header
    data_off = key_off + len(key_blob)

    buf = bytearray()
    buf += struct.pack("<IIIII", SFO_MAGIC, SFO_VERSION, key_off, data_off, n)
    for i, (key, fmt, dmax, raw) in enumerate(entries):
        buf += struct.pack("<HHIII", key_offsets[i], fmt, len(raw), dmax, data_offsets[i])
    buf += key_blob
    buf += data_blob
    open(path, "wb").write(bytes(buf))


def set_title(sfo_path, title):
    entries = read_sfo(sfo_path)
    found = False
    for e in entries:
        if e[0] == "TITLE":
            raw = title.encode("utf-8") + b"\0"
            if len(raw) > e[2]:
                e[2] = ((len(raw) + 3) // 4) * 4
                print("  (widened TITLE slot to %d bytes)" % e[2])
            e[3] = raw
            found = True
    if not found:
        entries.append(["TITLE", 0x0204, ((len(title.encode("utf-8")) + 4) // 4) * 4,
                        title.encode("utf-8") + b"\0"])
    write_sfo(sfo_path, entries)
    print("  TITLE = %s" % title)


TEMPLATE = """<?xml version="1.0" encoding="utf-8"?>
<livearea style="a1" format-ver="01.00" content-rev="1">
	<livearea-background>
		<image>bg.png</image>
	</livearea-background>
	<gate>
		<startup-image>startup.png</startup-image>
	</gate>
</livearea>
"""


def make_images(src, title):
    from PIL import Image

    img = Image.open(src).convert("RGB")

    def cover(size):
        w, h = img.size
        tw, th = size
        scale = max(tw / w, th / h)
        nw, nh = int(w * scale + 0.5), int(h * scale + 0.5)
        resized = img.resize((nw, nh), Image.LANCZOS)
        left = (nw - tw) // 2
        top = (nh - th) // 2
        return resized.crop((left, top, left + tw, top + th))

    os.makedirs(LA, exist_ok=True)
    cover((128, 128)).save(os.path.join(SCE_SYS, "icon0.png"))
    cover((960, 544)).save(os.path.join(SCE_SYS, "pic0.png"))
    cover((840, 500)).save(os.path.join(LA, "bg.png"))
    cover((280, 158)).save(os.path.join(LA, "startup.png"))
    io.open(os.path.join(LA, "template.xml"), "w", encoding="utf-8").write(TEMPLATE)
    print("  bubble images written from %s" % src)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--title", default="超级幻影猫")
    args = ap.parse_args()

    if not os.path.exists(args.image):
        raise SystemExit("image not found: %s" % args.image)

    print("building bubble assets")
    make_images(args.image, args.title)
    sfo = os.path.join(M0, "param.sfo")
    if os.path.exists(sfo):
        set_title(sfo, args.title)
    else:
        print("  param.sfo missing -- run build_link.py once first")
    print("done")


if __name__ == "__main__":
    main()

# -*- coding: utf-8 -*-
"""Convert one TMX level (+ tileset + player atlas) into flat binaries for the
PS Vita demo.  Usage:  python build_level.py [levelname=map100]

Outputs into  ../data/ :
  level0.bin     custom level pack (see format below)
  forest2.rgba   tileset RGBA pixels (dims are inside the tmx but also in gen_assets.h)
  cat_strip.rgba player animation strip (idle+run+jump) RGBA
  ../src/gen_assets.h  generated constants

level0.bin (little endian):
  char magic[4]="SCLV"; u32 version=1; u32 width,height,tilew,tileh;
  u32 layer_count;
    per layer: u32 name_len; name; u32 ntiles; u16 tiles[ntiles]
  u32 object_count;
    per object: u32 type_len; type; s32 x,y,w,h; u32 name_len; name
"""
import os, sys, re, zlib, base64, struct, plistlib
import xml.etree.ElementTree as ET
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
ASSETS = os.path.join(os.path.dirname(ROOT), "旧移植", "dist", "ux0_data", "supercat", "assets")
DATA = os.path.join(ROOT, "data")
SRC = os.path.join(ROOT, "src")
os.makedirs(DATA, exist_ok=True)
os.makedirs(SRC, exist_ok=True)


def decode_data(el):
    d = el.find("data")
    raw = base64.b64decode((d.text or "").strip())
    if raw[:1] == b"x":
        raw = zlib.decompress(raw)
    elif raw[:2] == b"\x1f\x8b":
        raw = zlib.decompress(raw, 16 + zlib.MAX_WBITS)
    n = len(raw) // 4
    return list(struct.unpack("<%dI" % n, raw[: n * 4]))


def parse_rect(s):
    nums = [int(x) for x in re.findall(r"-?\d+", s)]
    return nums[0], nums[1], nums[2], nums[3]


def build(levelname="map100"):
    tmx = None
    for cand in (os.path.join(ASSETS, "res", levelname + ".tmx"),):
        if os.path.exists(cand):
            tmx = cand
    if tmx is None:
        raise SystemExit("tmx not found: " + levelname)

    root = ET.parse(tmx).getroot()
    W = int(root.attrib["width"]); H = int(root.attrib["height"])
    tw = int(root.attrib["tilewidth"]); th = int(root.attrib["tileheight"])
    printf = lambda *a: print(*a)

    ts = next(root.iter("tileset"))
    ts_w = int(next(ts.iter("image")).attrib["width"]); ts_h = int(next(ts.iter("image")).attrib["height"])
    ts_src = next(ts.iter("image")).attrib["source"]
    off = {"x": 0, "y": 0}
    oel = next(ts.iter("tileoffset"), None)
    if oel is not None:
        off = {"x": int(oel.attrib.get("x", 0)), "y": int(oel.attrib.get("y", 0))}

    layers = []
    for el in root.iter("layer"):
        tiles = decode_data(el)
        layers.append((el.attrib["name"], tiles))
        printf("layer %-16s %d tiles, nonempty %d" % (el.attrib["name"], len(tiles), sum(1 for v in tiles if v)))

    objects = []
    for og in root.iter("objectgroup"):
        for o in og.findall("object"):
            typ = o.attrib.get("type", "")
            x = int(float(o.attrib.get("x", 0))); y = int(float(o.attrib.get("y", 0)))
            w = int(float(o.attrib.get("width", 0))); h = int(float(o.attrib.get("height", 0)))
            nm = o.attrib.get("name", "")
            objects.append((typ, x, y, w, h, nm))
    printf("objects", len(objects))

    # ---- write level pack ----
    buf = bytearray()
    buf += b"SCLV"
    buf += struct.pack("<IIIII", 1, W, H, tw, th)
    buf += struct.pack("<I", len(layers))
    for name, tiles in layers:
        nb = name.encode("utf-8")
        buf += struct.pack("<I", len(nb)) + nb
        buf += struct.pack("<I", len(tiles))
        buf += struct.pack("<%dH" % len(tiles), *[min(v, 65535) for v in tiles])
    buf += struct.pack("<I", len(objects))
    for typ, x, y, w, h, nm in objects:
        tb = typ.encode("utf-8"); nb = nm.encode("utf-8")
        buf += struct.pack("<I", len(tb)) + tb
        buf += struct.pack("<iiii", x, y, w, h)
        buf += struct.pack("<I", len(nb)) + nb
    open(os.path.join(DATA, "level0.bin"), "wb").write(buf)
    printf("level0.bin", len(buf))

    # ---- tileset rgba ----
    ts_png = os.path.join(os.path.dirname(tmx), ts_src)
    im = Image.open(ts_png).convert("RGBA")
    printf("tileset png", im.size, "(expected %dx%d)" % (ts_w, ts_h))
    if im.size != (ts_w, ts_h):
        ts_w, ts_h = im.size
    open(os.path.join(DATA, "forest2.rgba"), "wb").write(im.tobytes())

    # ---- player strip: PlayerHuman idle/run/jumpup normalized to 80x88 ----
    plist_path = os.path.join(os.path.dirname(tmx), "PlayerCat.plist")
    pd = plistlib.load(open(plist_path, "rb"))
    atlas = Image.open(os.path.join(os.path.dirname(tmx), pd["metadata"]["textureFileName"])).convert("RGBA")
    PADW, PADH = 100, 150  # sourceSize of the frames
    all_frames = pd["frames"]
    idle = sorted(k for k in all_frames if "_huxi_" in k)
    run = sorted(k for k in all_frames if "_run_" in k)
    jmp = sorted(k for k in all_frames if "_jumpup_" in k)
    def crop_frame(k):
        fr = all_frames[k]
        x, y, w, h = parse_rect(fr["frame"])
        if fr.get("rotated"):
            return atlas.crop((x, y, x + h, y + w)).rotate(90, expand=True)
        return atlas.crop((x, y, x + w, y + h))
    names = idle + run + jmp
    tmp = Image.new("RGBA", (PADW * len(names), PADH), (0, 0, 0, 0))
    for i, k in enumerate(names):
        c = crop_frame(k)
        sr = parse_rect(all_frames[k]["sourceColorRect"])
        tmp.paste(c, (i * PADW + sr[0], sr[1]), c)
    # pad the strip width to a multiple of 16 pixels (GXM linear pitch alignment)
    W0 = PADW * len(names)
    WP = (W0 + 15) // 16 * 16
    strip = Image.new("RGBA", (WP, PADH), (0, 0, 0, 0))
    strip.paste(tmp, (0, 0))
    strip.save(os.path.join(DATA, "cat_strip.png"))
    open(os.path.join(DATA, "cat_strip.rgba"), "wb").write(strip.tobytes())
    printf("player frames", len(names), "idle", len(idle), "run", len(run), "jump", len(jmp), PADW, PADH)
    PL_FW, PL_FH = PADW, PADH
    PL_IDLE_N, PL_RUN_N, PL_JMP_N = len(idle), len(run), len(jmp)
    PL_RUN0, PL_JUMP0 = len(idle), len(idle) + len(run)

    # ---- generated header ----
    gh = """/* generated by build_level.py */
#ifndef GEN_ASSETS_H
#define GEN_ASSETS_H
#define TS_W %d
#define TS_H %d
#define TS_TILE %d
#define TS_OFFX %d
#define TS_OFFY %d
#define LVL_W %d
#define LVL_H %d
#define LVL_TW %d
#define LVL_TH %d
#define PL_FW %d
#define PL_FH %d
#define PL_IDLE0 %d
#define PL_IDLE_N %d
#define PL_RUN0 %d
#define PL_RUN_N %d
#define PL_JUMP0 %d
#define PL_JUMP_N %d
#endif
""" % (ts_w, ts_h, int(ts.attrib["tilewidth"]), off["x"], off["y"], W, H, tw, th,
       PL_FW, PL_FH, 0, PL_IDLE_N, PL_RUN0, PL_RUN_N, PL_JUMP0, PL_JMP_N)
    open(os.path.join(SRC, "gen_assets.h"), "w", encoding="utf-8").write(gh)
    printf("gen_assets.h written")


if __name__ == "__main__":
    build(sys.argv[1] if len(sys.argv) > 1 else "map100")

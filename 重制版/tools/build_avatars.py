# -*- coding: utf-8 -*-
"""Build animation strips for all 16 original avatars + a head-icon atlas.

data/av{i}.rgba   2608x150 RGBA strip (idle 3 + run 17 + jump 6, cell 100x150)
data/av_heads.rgba 768x192: 16 hero_head_*.png icons (90x90 each, 8 per row)
"""
import os, re, plistlib
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RES = os.path.join(os.path.dirname(ROOT), "旧移植", "dist", "ux0_data", "supercat", "assets", "res")
DATA = os.path.join(ROOT, "data")

# original avatar order (avatarData.jsc): plist base, head png, name
AVATARS = [
    ("PlayerCat", "hero_head_1_cat.png", "Cat"),
    ("PlayerHuman", "hero_head_2_kevo.png", "Kevo"),
    ("Player_Girl", "hero_head_6_girl.png", "Girl"),
    ("Player_J", "hero_head_10_tiny.png", "Tiny"),
    ("Player_Marvin", "hero_head_8_marvin.png", "Marvin"),
    ("Player_TiaoZi", "hero_head_4_cap.png", "Cop"),
    ("Player_NASA", "hero_head_5_space.png", "Space"),
    ("Player_Beer", "hero_head_9_bear.png", "bear"),
    ("Player_Dracula", "hero_head_7_vampire.png", "Vampire"),
    ("Player_DaVinci", "hero_head_3_flash.png", "Flash"),
    ("Player_Robot", "hero_head_11_android.png", "Android1"),
    ("Player_M", "hero_head_12_m.png", "MaNtIs"),
    ("Player_fox", "hero_head_13_fox.png", "Fox"),
    ("Player_Rabbit", "hero_head_14_rabbit.png", "Robbit"),
    ("PlayerSkeleton", "hero_head_15_holloween.png", "Holloween5"),
    ("Player_Blast", "hero_head_16_blast.png", "Blast"),
]

CW, CH = 100, 150
NIDLE, NRUN, NJUMP = 3, 17, 6
STRIP_W = 2608  # (26*100=2600 padded to 16)


def nums(s):
    return [int(x) for x in re.findall(r"-?\d+", s)]


def pick(lst, n):
    if not lst:
        return [None] * n
    if len(lst) >= n:
        return [lst[round(i * (len(lst) - 1) / (n - 1))] for i in range(n)]
    return [lst[i % len(lst)] for i in range(n)]


def crop_frame(atlas, fr):
    x, y, w, h = nums(fr["frame"])
    if fr.get("rotated"):
        return atlas.crop((x, y, x + h, y + w)).rotate(90, expand=True)
    return atlas.crop((x, y, x + w, y + h))


for idx, (base, head, disp) in enumerate(AVATARS):
    pd = plistlib.load(open(os.path.join(RES, base + ".plist"), "rb"))
    atlas = Image.open(os.path.join(RES, pd["metadata"]["textureFileName"])).convert("RGBA")
    frames = pd["frames"]
    keys = list(frames)
    huxi = sorted(k for k in keys if "huxi" in k.lower() and "huxi2" not in k.lower() and "smash" not in k.lower())
    run = sorted(k for k in keys if "run" in k.lower() and "fast" not in k.lower())
    jump = sorted(k for k in keys if "jump" in k.lower())

    def std(lst):
        p = [k for k in lst if nums(frames[k].get("sourceSize", "")) == [100, 150]]
        return p if p else lst

    huxi = std(huxi); run = std(run); jump = std(jump)
    idle3 = pick(huxi, NIDLE)
    run17 = pick(run, NRUN)
    jmp6 = pick(jump, NJUMP) if jump else run17[:NJUMP]
    cells = idle3 + run17 + jmp6
    strip = Image.new("RGBA", (STRIP_W, CH), (0, 0, 0, 0))
    for i, k in enumerate(cells):
        if k is None:
            continue
        fr = frames[k]
        im = crop_frame(atlas, fr)
        sr = nums(fr["sourceColorRect"]) if "sourceColorRect" in fr else None
        ss = nums(fr["sourceSize"]) if "sourceSize" in fr else None
        if ss == [100, 150] and sr is not None and im.size[0] == sr[2] and im.size[1] == sr[3]:
            strip.paste(im, (i * CW + sr[0], sr[1]), im)
        else:
            scale = min(CW / im.width, CH / im.height)
            nw, nh = max(1, int(im.width * scale)), max(1, int(im.height * scale))
            im2 = im.resize((nw, nh), Image.LANCZOS)
            strip.paste(im2, (i * CW + (CW - nw) // 2, CH - nh), im2)
    open(os.path.join(DATA, "av%d.rgba" % idx), "wb").write(strip.tobytes())
    print("av%-2d %-12s %-18s idle %3d run %3d jump %3d" % (idx, disp, base, len(huxi), len(run), len(jump)))

# heads atlas
HW, HH = 768, 192
heads = Image.new("RGBA", (HW, HH), (0, 0, 0, 0))
for i, (base, head, disp) in enumerate(AVATARS):
    im = Image.open(os.path.join(RES, head)).convert("RGBA")
    if im.size != (90, 90):
        im = im.resize((90, 90))
    heads.alpha_composite(im, ((i % 8) * 90, (i // 8) * 90))
open(os.path.join(DATA, "av_heads.rgba"), "wb").write(heads.tobytes())
heads.save(os.path.join(DATA, "av_heads.png"))
print("heads atlas %dx%d" % (HW, HH))

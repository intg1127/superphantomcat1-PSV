# -*- coding: utf-8 -*-
from PIL import Image, ImageDraw, ImageFont

text = "\u6309\u25cb\u8fdb\u5165"   # 按○进入
font = ImageFont.truetype(r"C:\Windows\Fonts\msyh.ttc", 44)
tmp = Image.new("RGBA", (10, 10))
dx = ImageDraw.Draw(tmp)
bbox = dx.textbbox((0, 0), text, font=font)
w = bbox[2] - bbox[0]
h = bbox[3] - bbox[1]
pad = 8
W, H = w + pad * 2, h + pad * 2
img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
ox, oy = pad - bbox[0], pad - bbox[1]
for ddx in (-2, -1, 0, 1, 2):
    for ddy in (-2, -1, 0, 1, 2):
        d.text((ox + ddx, oy + ddy), text, font=font, fill=(0, 0, 0, 255))
d.text((ox, oy), text, font=font, fill=(255, 255, 255, 255))
img.save(r"dist\ux0_data\supercat\assets\res\hint_kou.png")
print("hint png written", img.size)

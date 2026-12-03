#!/usr/bin/env python3
"""Generates the local test images used by the stub core (YOMI_STUB_CORE=ON)."""
import os, sys
from PIL import Image, ImageDraw, ImageFont
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "images")
os.makedirs(out, exist_ok=True)
font_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../resources/font/font.ttf")
def font(n): return ImageFont.truetype(font_path, n)

def page(i, w, h, bg, fg, border=0):
    im = Image.new("RGB", (w, h), (255, 255, 255) if border else bg)
    d = ImageDraw.Draw(im)
    if border: d.rectangle([border, border, w - border - 1, h - border - 1], fill=bg)
    for k in range(0, h, 100):
        d.line([(border, k), (w - border, k)], fill=fg if k % 500 == 0 else tuple((a + b) // 2 for a, b in zip(bg, fg)), width=2)
    d.text((w // 2, h // 2), str(i), font=font(w // 3), fill=fg, anchor="mm")
    d.text((w // 2, 80 + border), "第 %d 页 / page %d" % (i, i), font=font(48), fill=fg, anchor="mm")
    d.rectangle([border + 4, border + 4, w - border - 5, h - border - 5], outline=fg, width=6)
    return im

cols = [((250, 240, 220), (120, 40, 40)), ((220, 235, 250), (30, 60, 120)), ((225, 245, 225), (30, 100, 50)), ((245, 225, 245), (110, 40, 110))]
n = 1
for ch in (1, 2):
    for i in range(1, 9):
        bg, fg = cols[(i + ch) % 4]
        name = "c%d_%02d" % (ch, i)
        if i == 4:      # wide spread (split test), jpeg
            im = page(i, 2000, 1400, bg, fg); im.save(os.path.join(out, name + ".jpg"), quality=88)
        elif i == 6:    # white border (crop test), png
            im = page(i, 900, 1300, bg, fg, border=70); im.save(os.path.join(out, name + ".png"))
        elif i == 7:    # webp
            im = page(i, 1000, 1500, bg, fg); p = os.path.join(out, name + ".png"); im.save(p)
            os.system("cwebp -quiet -q 85 %s -o %s" % (p, os.path.join(out, name + ".webp"))); os.remove(p)
        else:
            im = page(i, 1000, 1500, bg, fg); im.save(os.path.join(out, name + ".jpg"), quality=88)
# a tall strip for webtoon-like pages
for i in range(1, 4):
    bg, fg = cols[i % 4]
    im = Image.new("RGB", (800, 5200), bg); d = ImageDraw.Draw(im)
    for k in range(0, 5200, 200):
        d.rectangle([0, k, 800, k + 100], fill=tuple(int(c * 0.93) for c in bg))
        d.text((400, k + 50), "strip %d  y=%d" % (i, k), font=font(40), fill=fg, anchor="mm")
    im.save(os.path.join(out, "w_%d.jpg" % i), quality=85)
# covers
for i in range(1, 7):
    bg, fg = cols[i % 4]
    im = Image.new("RGB", (300, 420), bg); d = ImageDraw.Draw(im)
    d.text((150, 210), "封面\n%d" % i, font=font(60), fill=fg, anchor="mm", align="center")
    im.save(os.path.join(out, "cover%d.jpg" % i), quality=85)
# a deliberately broken file
open(os.path.join(out, "broken.jpg"), "wb").write(b"\xff\xd8\xff\xe0not really a jpeg")
# The app icon is not generated here: it comes from nx-zoo/brand (tools/icons.js).

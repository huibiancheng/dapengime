# -*- coding: utf-8 -*-
"""把生成的 PNG 图标做成 Windows 用的 dapeng.ico。

做三件事：
1. 抠掉背景水印——水印是浅灰色的字，靠「深蓝背景连通域」反向取鸟，
   水印不跟鸟相连，自然被丢掉；
2. 重画深蓝圆角底（原图的 AI 水印所在角落也被覆盖）；
3. 输出 16/20/24/32/40/48/64/96/128/256 十个尺寸的 ico。

用法： python make_icon.py 源图.png [输出.ico]
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter

NAVY_DARK = (10, 22, 37)
NAVY_LIGHT = (26, 46, 72)
GOLD = (240, 169, 59)


def bird_mask(img):
    """取金色鸟身。

    直接按「非背景」取会把右下角的浅灰水印字一起当成鸟。
    改成按金色取：r 明显大于 b 才可能是鸟；水印是灰白字（r≈g≈b）自然落选。
    再用「从四角泛洪的非金色区域」补上鸟身内部的深色描边（那些区域被金色
    包住，泛洪到不了，属于鸟的一部分）。
    """
    w, h = img.size
    px = img.convert("RGB").load()
    gold = Image.new("L", (w, h), 0)
    gp = gold.load()
    for y in range(h):
        for x in range(w):
            r, g, b = px[x, y]
            if r > 90 and r - b > 35:
                gp[x, y] = 255

    not_gold = gold.point(lambda v: 0 if v else 255)
    for corner in ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1)):
        if not_gold.getpixel(corner) == 255:
            ImageDraw.floodfill(not_gold, corner, 128)
    # 128 = 与外界连通的非金色区域（背景 + 水印）→ 丢掉
    return not_gold.point(lambda v: 0 if v == 128 else 255)


def build(src_path, out_path):
    img = Image.open(src_path).convert("RGB")
    size = img.size[0]

    bird = bird_mask(img).filter(ImageFilter.GaussianBlur(1.0))

    # 新底：深蓝 + 居中淡光晕
    canvas = Image.new("RGB", (size, size), NAVY_DARK)
    glow = Image.radial_gradient("L").resize((size, size))
    glow = glow.point(lambda v: max(0, 120 - abs(v - 128)))
    canvas.paste(Image.new("RGB", (size, size), NAVY_LIGHT), (0, 0), glow)
    canvas.paste(img, (0, 0), bird)

    # 圆角 + 透明外角
    radius = int(size * 0.19)
    alpha = Image.new("L", (size, size), 0)
    ImageDraw.Draw(alpha).rounded_rectangle([0, 0, size - 1, size - 1], radius, fill=255)
    out = canvas.convert("RGBA")
    out.putalpha(alpha)

    os.makedirs(os.path.dirname(out_path) or ".", exist_ok=True)
    out.save(out_path, sizes=[(16, 16), (20, 20), (24, 24), (32, 32), (40, 40),
                              (48, 48), (64, 64), (96, 96), (128, 128), (256, 256)])
    png = os.path.splitext(out_path)[0] + "_256.png"
    out.resize((256, 256), Image.LANCZOS).save(png)
    print("ico:", out_path, os.path.getsize(out_path), "bytes")
    print("png:", png)

    # 预览小尺寸效果
    for s in (16, 32, 48):
        out.resize((s, s), Image.LANCZOS).resize((s * 6, s * 6), Image.NEAREST).save(
            os.path.splitext(out_path)[0] + "_preview_%d.png" % s)
    print("preview written")


if __name__ == "__main__":
    src = sys.argv[1]
    dst = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "dapeng.ico")
    build(src, dst)

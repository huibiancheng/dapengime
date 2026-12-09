# -*- coding: utf-8 -*-
"""从 Windows 端的蓝色线稿大鹏生成 Android 的 app icon。

源图默认用 platforms/windows/assets/source_peng_line.png（1024px 线稿原图），
成品与 windows/assets/dapeng_256.png 是同一只鸟，只是这里从原始分辨率出发，
192/432px 的自适应前景不会糊。取图方式和 make_icon_line.py 一致：按「蓝色浓度」
(b - r) 取 alpha，白底与灰水印自然落选。

设计：
  白色圆角底 + 蓝色线稿鸟 —— 线稿在深色壁纸/浅色壁纸上都能看清，缩到 48px 也认得出。

产出：
  res/mipmap-*/ic_launcher.png            传统图标（白底圆角 + 蓝鸟）
  res/mipmap-*/ic_launcher_round.png      圆形图标
  res/mipmap-*/ic_launcher_foreground.png 自适应前景（透明底，鸟在安全区内）
  res/mipmap-anydpi-v26/ic_launcher.xml   自适应图标
  res/drawable/ic_launcher_background.xml 自适应底色（白色 shape，不占 values）

用法： python3 platforms/android/tools/make_icons.py [源图]
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter

BLUE = (24, 119, 242)      # #1877F2，与 Windows 端一致
PLATE = (255, 255, 255)    # 白色底

HERE = os.path.dirname(os.path.abspath(__file__))
RES = os.path.join(HERE, "..", "app", "src", "main", "res")
DEFAULT_SRC = os.path.join(HERE, "..", "..", "windows", "assets", "source_peng_line.png")

# 传统图标：mdpi..xxxhdpi → 48/72/96/144/192
LEGACY = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}
# 自适应图标图层是 108dp
ADAPTIVE = {"mdpi": 108, "hdpi": 162, "xhdpi": 216, "xxhdpi": 324, "xxxhdpi": 432}


def blue_alpha(img):
    """蓝色浓度 (b-r) 当 alpha：白底 / 灰水印的 b-r≈0，自然被排除。"""
    img = img.convert("RGB")
    w, h = img.size
    px = img.load()
    a = Image.new("L", (w, h), 0)
    ap = a.load()
    for y in range(h):
        for x in range(w):
            r, g, b = px[x, y]
            d = b - r
            if d > 20:
                ap[x, y] = min(255, d * 4)
    return a


def bird_rgba(src):
    """纯蓝线稿（RGBA 透明底），裁到实际包围盒。"""
    img = Image.open(src).convert("RGB")
    alpha = blue_alpha(img).filter(ImageFilter.GaussianBlur(0.6))
    bird = Image.new("RGBA", img.size, BLUE + (0,))
    bird.putalpha(alpha)
    box = alpha.getbbox()
    return bird.crop(box) if box else bird


def fit(bird, target_w, thicken=False):
    w, h = bird.size
    scale = target_w / float(w)
    im = bird.resize((max(1, int(round(w * scale))), max(1, int(round(h * scale)))),
                     Image.LANCZOS)
    if thicken:
        # 小尺寸下线会细到断：把 alpha 向外胀 1px，轮廓不至于糊掉
        r, g, b, a = im.split()
        im.putalpha(a.filter(ImageFilter.MaxFilter(3)))
    return im


def write(path, im):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    im.save(path)
    print("  %s  %dx%d" % (os.path.relpath(path, RES), im.size[0], im.size[1]))


def plate(size):
    """白色底（整块铺满，圆角/圆形由 alpha 裁）。"""
    return Image.new("RGB", (size, size), PLATE)


def build(src):
    bird = bird_rgba(src)
    print("鸟身包围盒:", bird.size)

    # ---- 传统图标：白底圆角 + 蓝鸟 ----
    for dpi, size in LEGACY.items():
        canvas = plate(size)
        b = fit(bird, int(size * 0.72), thicken=size <= 96)
        canvas.paste(b, ((size - b.size[0]) // 2, (size - b.size[1]) // 2), b)

        alpha = Image.new("L", (size, size), 0)
        ImageDraw.Draw(alpha).rounded_rectangle([0, 0, size - 1, size - 1],
                                                int(size * 0.22), fill=255)
        out = canvas.convert("RGBA")
        out.putalpha(alpha)
        write(os.path.join(RES, "mipmap-" + dpi, "ic_launcher.png"), out)

        alpha = Image.new("L", (size, size), 0)
        ImageDraw.Draw(alpha).ellipse([0, 0, size - 1, size - 1], fill=255)
        rnd = canvas.convert("RGBA")
        rnd.putalpha(alpha)
        write(os.path.join(RES, "mipmap-" + dpi, "ic_launcher_round.png"), rnd)

    # ---- 自适应前景：108dp 画布，鸟收在中央安全区 ----
    for dpi, size in ADAPTIVE.items():
        fg = Image.new("RGBA", (size, size), (0, 0, 0, 0))
        b = fit(bird, int(size * 0.56))   # 108 里约占 60dp，留在 66dp 安全圆内
        fg.paste(b, ((size - b.size[0]) // 2, (size - b.size[1]) // 2), b)
        write(os.path.join(RES, "mipmap-" + dpi, "ic_launcher_foreground.png"), fg)

    # ---- 自适应图标 xml + 底色 drawable ----
    xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
        '    <background android:drawable="@drawable/ic_launcher_background" />\n'
        '    <foreground android:drawable="@mipmap/ic_launcher_foreground" />\n'
        '</adaptive-icon>\n'
    )
    p = os.path.join(RES, "mipmap-anydpi-v26", "ic_launcher.xml")
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w", encoding="utf-8") as f:
        f.write(xml)
    print("  mipmap-anydpi-v26/ic_launcher.xml")

    # 底色用 drawable（shape），不新增 values 文件：Gradle 资源合并对多个 values
    # 文件会做 COPY_ATTRIBUTES，在本机沙箱里会被 fchmod 拦掉。
    bg = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<shape xmlns:android="http://schemas.android.com/apk/res/android"\n'
        '    android:shape="rectangle">\n'
        '    <solid android:color="#FFFFFF" />\n'
        '</shape>\n'
    )
    p = os.path.join(RES, "drawable", "ic_launcher_background.xml")
    with open(p, "w", encoding="utf-8") as f:
        f.write(bg)
    print("  drawable/ic_launcher_background.xml")

    # ---- 预览：浅底 + 模拟启动器圆形遮罩 ----
    prev = Image.new("RGBA", (2 * 200 + 40, 200), (236, 238, 241, 255))
    for i, size in enumerate((192, 96)):
        canvas = plate(size)
        b = fit(bird, int(size * 0.72), thicken=size <= 96)
        canvas.paste(b, ((size - b.size[0]) // 2, (size - b.size[1]) // 2), b)
        im = canvas.convert("RGBA")
        mask = Image.new("L", (size, size), 0)
        ImageDraw.Draw(mask).ellipse([0, 0, size - 1, size - 1], fill=255)
        im.putalpha(mask)
        prev.paste(im, (20 + i * 200 + (192 - size) // 2, (200 - size) // 2), im)
    out = os.path.join(HERE, "icon_preview.png")
    prev.save(out)
    print("预览:", out)


if __name__ == "__main__":
    build(sys.argv[1] if len(sys.argv) > 1 else DEFAULT_SRC)

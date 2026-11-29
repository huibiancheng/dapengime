# -*- coding: utf-8 -*-
"""把「蓝色线条大鹏」做成 Windows 图标。

和 make_icon.py 的区别：
- 线条图没有实心鸟身，按「蓝色浓度」取 alpha，白底自然变透明；
- 细节太多，直接缩到 16/32 px 会糊成一团，所以**每个尺寸单独加粗**：
  尺寸越小，线宽膨胀越多（k 越大），保证小图标还有清晰轮廓；
- 每个尺寸的帧单独生成再拼成多帧 ICO（PIL 的 sizes= 只能整体缩放一张图）。

用法： python make_icon_line.py 源图.png [输出.ico]
"""
import io
import os
import struct
import sys

from PIL import Image, ImageFilter

BLUE = (24, 119, 242)          # #1877F2
SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]


def blue_alpha(img):
    """蓝色浓度当 alpha：白底/灰水印的 b-r 接近 0，自然被排除。"""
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


def square_canvas(alpha, size=1024, pad_ratio=0.08):
    """按图形外接框裁切，居中放进正方形画布，四周留统一边距。"""
    bb = alpha.getbbox()
    if not bb:
        return Image.new("L", (size, size), 0)
    cw, ch = bb[2] - bb[0], bb[3] - bb[1]
    side = max(cw, ch)
    cx = (bb[0] + bb[2]) // 2
    cy = (bb[1] + bb[3]) // 2
    box = (cx - side // 2, cy - side // 2, cx - side // 2 + side, cy - side // 2 + side)
    crop = Image.new("L", (side, side), 0)
    crop.paste(alpha.crop(box), (0, 0))

    pad = int(size * pad_ratio)
    inner = size - 2 * pad
    canvas = Image.new("L", (size, size), 0)
    canvas.paste(crop.resize((inner, inner), Image.LANCZOS), (pad, pad))
    return canvas


def thicken_for(size, mode="coarse", base=1024):
    """尺寸越小，线宽膨胀越多；返回 MaxFilter 的奇数窗口。

    coarse：线条本身就粗的极简稿，只需在 16/20/24 轻微加粗；
    fine  ：细节密的细线稿，要按缩小倍数放大线宽（否则小尺寸断成碎点）。
    """
    if mode == "coarse":
        return {16: 5, 20: 5, 24: 3}.get(size, 1)
    k = max(1, int(round(base / float(size) * 0.52)))
    if k % 2 == 0:
        k += 1
    return min(k, 41)


def colored(alpha, size):
    """alpha -> 纯蓝 RGBA。"""
    a = alpha.point(lambda v: v)
    rgb = Image.new("RGBA", (size, size), BLUE + (255,))
    rgb.putalpha(a)
    return rgb


def single_frame(frame, size):
    """借用 PIL 自己保存单帧 ico，拿到它写好的帧数据块（小尺寸是 DIB，256 是 PNG）。"""
    buf = io.BytesIO()
    frame.save(buf, format="ICO", sizes=[(size, size)])
    data = buf.getvalue()
    n = struct.unpack("<H", data[4:6])[0]
    if n != 1:
        raise RuntimeError("单帧 ico 意外包含 %d 帧" % n)
    _, _, _, _, _, _, sz, off = struct.unpack("<BBBBHHII", data[6:22])
    return data[off:off + sz]


def write_ico(frames, path):
    """frames: [(size, blob)] -> 标准 ICO。"""
    n = len(frames)
    header = struct.pack("<HHH", 0, 1, n)
    dirs = b""
    blobs = b""
    offset = 6 + 16 * n
    for size, blob in frames:
        w = 0 if size >= 256 else size
        h = 0 if size >= 256 else size
        dirs += struct.pack("<BBBBHHII", w, h, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
        blobs += blob
    with open(path, "wb") as f:
        f.write(header + dirs + blobs)


def build(src_path, out_path, mode="coarse"):
    src = Image.open(src_path)
    base = square_canvas(blue_alpha(src))

    frames = []
    previews = {}
    for s in SIZES:
        k = thicken_for(s, mode)
        a = base if k == 1 else base.filter(ImageFilter.MaxFilter(k))
        small = a.resize((s, s), Image.LANCZOS)
        frame = colored(small, s)
        frames.append((s, single_frame(frame, s)))
        if s in (16, 32, 48):
            previews[s] = frame

    os.makedirs(os.path.dirname(out_path) or ".", exist_ok=True)
    write_ico(frames, out_path)
    print("ico:", out_path, os.path.getsize(out_path), "bytes,", len(frames), "帧")

    big = colored(base.resize((256, 256), Image.LANCZOS), 256)
    png = os.path.splitext(out_path)[0] + "_256.png"
    big.save(png)
    print("png:", png)

    stem = os.path.splitext(out_path)[0]
    for s, frame in previews.items():
        frame.resize((s * 6, s * 6), Image.NEAREST).save("%s_preview_%d.png" % (stem, s))
    print("preview written")


if __name__ == "__main__":
    src = sys.argv[1]
    dst = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "dapeng.ico")
    mode = sys.argv[3] if len(sys.argv) > 3 else "coarse"
    build(src, dst, mode)

#!/usr/bin/env python3
"""build_eng_full.py — 构建全量英文候选词库 eng.bin（DPENG001 格式）

背景：原 eng.bin 只收 SUBTLEX-US 词频前 3 万词（tools/build_eng.cpp），
覆盖不够全——用户实测 university 这类常见词都缺。本脚本在保留真实词频
的前提下，用全量英文词表把覆盖补全。

合并策略（优先级从低到高，高优先级覆盖低优先级的词频）：
  1. 全量词表 base：dwyl/english-words 的 words_alpha.txt（37 万纯 a-z
     单词，无短语），一律 freq=1。来源：
     https://github.com/dwyl/english-words（公有领域）。
     下载：curl -sL <raw>/words_alpha.txt | tr -d '\\r' > words.txt
  2. curated 补充：tools/eng_curated.txt（人工整理，带估计词频），
     只补 base 里没有的词。
  3. 真实词频覆盖：现有 eng.bin（SUBTLEX-US 词频 + curated），它的词频
     最可信，覆盖前两层。

freq=1 的含义：core 侧权重 = 10000 + log10(freq)*100 - 30，freq=1 折 9970，
排在有词频的词之后；且低于中英混排的 freq>=4 门槛——补进来的低频词不会
在拼音串里误触发混排，但整词精确输入照样能被 6.4 置顶（HasWord 二分，
不看词频）。

输出 data/eng.bin（小端）：
  magic "DPENG001" | count u32 | 词条×count：u16 len | word | u32 freq
  词条按单词升序（core 侧二分找前缀区间）。

用法（仓库根目录）：
  python3 tools/build_eng_full.py \
      --full-list /path/to/words_alpha.txt \
      --freq-from data/eng.bin \
      --curated tools/eng_curated.txt \
      --out data/eng.bin

  --freq-from 缺省读 data/eng.bin；重跑时读的是上一版（真实词频已保留，
  幂等）。--full-list 必须是纯 a-z、每行一词（先 tr -d '\\r' 去 CRLF）。
"""
import argparse
import os
import struct
import sys


def read_eng_bin(path):
    """读现有 eng.bin → {word: freq}。坏文件直接报错（不静默）。"""
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"DPENG001":
        raise ValueError(f"{path} 不是 DPENG001 格式")
    count = struct.unpack("<I", data[8:12])[0]
    off = 12
    freqs = {}
    for _ in range(count):
        (ln,) = struct.unpack("<H", data[off : off + 2])
        off += 2
        w = data[off : off + ln].decode("utf-8", "replace")
        off += ln
        (fr,) = struct.unpack("<I", data[off : off + 4])
        off += 4
        freqs[w] = fr
    return freqs


def is_good_word(w):
    """与 build_eng.cpp 的 IsGoodWord 一致：2-32 位纯小写 a-z。"""
    return 2 <= len(w) <= 32 and w.isascii() and w.isalpha() and w.islower()


def read_full_list(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return [ln.strip() for ln in f]


def read_curated(path):
    """eng_curated.txt：# 注释，行内「单词 估计词频」。"""
    out = {}
    if not os.path.exists(path):
        return out
    with open(path, encoding="utf-8") as f:
        for ln in f:
            ln = ln.split("#", 1)[0].strip()
            if not ln:
                continue
            parts = ln.split()
            if len(parts) != 2:
                continue
            w, fr = parts
            if not is_good_word(w):
                continue
            try:
                fr = max(1, int(fr))
            except ValueError:
                fr = 1
            out[w] = fr
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--full-list", required=True,
                    help="全量词表（每行一词，纯 a-z，已去 CRLF）")
    ap.add_argument("--freq-from", default="data/eng.bin",
                    help="真实词频来源（现有 eng.bin），缺省 data/eng.bin")
    ap.add_argument("--curated", default="tools/eng_curated.txt",
                    help="人工补充词表（带估计词频）")
    ap.add_argument("--out", default="data/eng.bin")
    args = ap.parse_args()

    merged = {}

    # 1) 全量词表 base：freq=1
    n_base = 0
    for w in read_full_list(args.full_list):
        if is_good_word(w):
            merged[w] = 1
            n_base += 1
    print(f"[1/3] 全量词表 base：{n_base} 词（freq=1）")

    # 2) curated 补充：估计词频，只补 base 缺的词
    curated = read_curated(args.curated)
    n_cur = 0
    for w, fr in curated.items():
        if w not in merged:
            merged[w] = fr
            n_cur += 1
    print(f"[2/3] curated 补充：新增 {n_cur} 词（共 {len(curated)}）")

    # 3) 真实词频覆盖：现有 eng.bin 的词频最可信
    if os.path.exists(args.freq_from) and os.path.abspath(args.freq_from) != os.path.abspath(args.out):
        freqs = read_eng_bin(args.freq_from)
        n_real = 0
        for w, fr in freqs.items():
            merged[w] = fr  # 覆盖 freq=1；也补全量表没有的词
            if fr > 1:
                n_real += 1
        print(f"[3/3] 真实词频覆盖：{len(freqs)} 词（其中 {n_real} 词 freq>1）")
    else:
        print("[3/3] 无真实词频来源（--freq-from 不存在或即输出本身），"
              "全部沿用 base/curated 词频")

    # 升序写出
    words = sorted(merged)
    out = bytearray(b"DPENG001")
    out += struct.pack("<I", len(words))
    for w in words:
        wb = w.encode("utf-8")
        out += struct.pack("<H", len(wb))
        out += wb
        out += struct.pack("<I", merged[w])
    with open(args.out, "wb") as f:
        f.write(bytes(out))

    n_freq = sum(1 for w in words if merged[w] > 1)
    print(f"完成：{args.out} 共 {len(words)} 词"
          f"（有真实词频 {n_freq}，freq=1 补全 {len(words) - n_freq}），"
          f"{os.path.getsize(args.out)} 字节")


if __name__ == "__main__":
    sys.exit(main())
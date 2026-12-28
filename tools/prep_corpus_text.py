#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把公开语料转成 build_word_bigram.py 能直接读的纯文本（一行一段）。

支持的输入（可任意组合）：
  --lccc PATH...      silver/lccc 的 *.jsonl.gz：每行是一个 JSON 数组（词间带空格）
  --aishell1 PATH...  AISHELL-1 aishell_transcript_v0.8.txt（id + 空格分词的汉字）
  --aishell3 PATH...  AISHELL-3 train/content.txt 或 test/content.txt（wav + 汉字 拼音 对）
  --magicdata PATH... MagicData 自然口语对话的 TXT 目录 / 文件（[起止] 说话人 性别 文本）
  --text PATH...      普通 UTF-8 文本，一行一段，原样保留

输出一行一段：去掉分词空格、拼音、时间轴与 [LAUGHTER] 这类噪音标签，
只保留汉字和标点（build_word_bigram.py 内部按 CJK 连续段再切一次）。
可按 --max-chars 截断，控制后续分词耗时与内存。

用法示例：
  python3 tools/prep_corpus_text.py \
      --lccc ~/.cache/dapengime/lccc_base_train.jsonl.gz \
      --aishell1 ~/.cache/dapengime/aishell1_transcript.txt \
      --aishell3 ~/.cache/dapengime/aishell3_train.txt ~/.cache/dapengime/aishell3_test.txt \
      --magicdata ~/.cache/dapengime/magicdata_txt \
      --max-chars 40000000 --out ~/.cache/dapengime/spoken.txt
"""

import argparse
import gzip
import io
import json
import os
import re
import sys

CJK_RE = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]")
TAG_RE = re.compile(r"\[[A-Z]+\]")


def is_cjk(ch):
    return bool(CJK_RE.match(ch))


def has_cjk(s):
    return bool(CJK_RE.search(s))


def iter_lccc(path):
    """每行 JSON 数组：['我 先 去 穿 衣 服', ...] → 去掉词间空格。"""
    opener = gzip.open if path.endswith(".gz") else io.open
    with opener(path, "rt", encoding="utf-8", errors="ignore") as f:
        for line in f:
            try:
                d = json.loads(line)
            except Exception:
                continue
            if not isinstance(d, list):
                continue
            for utt in d:
                if isinstance(utt, str):
                    t = utt.replace(" ", "").replace("\u3000", "").strip()
                    if t:
                        yield t


def iter_aishell1(path):
    """`BAC009S0002W0122 而 对 楼市 成交 ...` → 去掉句首 id 与词间空格。"""
    with io.open(path, encoding="utf-8", errors="ignore") as f:
        for line in f:
            parts = line.strip().split(None, 1)
            if len(parts) != 2:
                continue
            t = parts[1].replace(" ", "")
            if has_cjk(t):
                yield t


def iter_aishell3(path):
    """`SSB00050001.wav<TAB>广 guang3 州 zhou1 ...` → 只留汉字。"""
    with io.open(path, encoding="utf-8", errors="ignore") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 2:
                continue
            toks = [w for w in parts[1].split() if any(is_cjk(c) for c in w)]
            t = "".join(toks)
            if t:
                yield t


def iter_magicdata(path):
    """`[1.64,3.79]<TAB>G0019<TAB>Male<TAB>嗯，金融这方面儿……`"""
    paths = []
    if os.path.isdir(path):
        for name in sorted(os.listdir(path)):
            if name.endswith(".txt"):
                paths.append(os.path.join(path, name))
    else:
        paths.append(path)
    for p in paths:
        with io.open(p, encoding="utf-8-sig", errors="ignore") as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                if len(parts) < 4:
                    continue
                t = TAG_RE.sub("", parts[3]).strip()
                # 去掉标签后只剩标点/空白的不收
                if has_cjk(t):
                    yield t


def iter_text(path):
    with io.open(path, encoding="utf-8", errors="ignore") as f:
        for line in f:
            t = line.strip()
            if t:
                yield t


def main():
    ap = argparse.ArgumentParser(description="公开语料 → 纯文本（一行一段）")
    ap.add_argument("--lccc", nargs="+", default=[])
    ap.add_argument("--aishell1", nargs="+", default=[])
    ap.add_argument("--aishell3", nargs="+", default=[])
    ap.add_argument("--magicdata", nargs="+", default=[])
    ap.add_argument("--text", nargs="+", default=[])
    ap.add_argument("--max-chars", type=int, default=0,
                    help="写到多少个汉字就停（0 = 不限）")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    sources = []
    for p in args.lccc:
        sources.append((p, iter_lccc(p)))
    for p in args.aishell1:
        sources.append((p, iter_aishell1(p)))
    for p in args.aishell3:
        sources.append((p, iter_aishell3(p)))
    for p in args.magicdata:
        sources.append((p, iter_magicdata(p)))
    for p in args.text:
        sources.append((p, iter_text(p)))
    if not sources:
        sys.stderr.write("至少要给一种语料\n")
        return 1

    total = 0
    lines = 0
    with io.open(args.out, "w", encoding="utf-8") as w:
        for name, it in sources:
            n0, c0 = lines, total
            for t in it:
                w.write(t + "\n")
                lines += 1
                total += sum(1 for ch in t if is_cjk(ch))
                if args.max_chars and total >= args.max_chars:
                    break
            sys.stdout.write("%s: %d 行 / %d 汉字\n" % (name, lines - n0, total - c0))
            if args.max_chars and total >= args.max_chars:
                break
    sys.stdout.write("合计 %d 行 / %d 汉字 → %s\n" % (lines, total, args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())

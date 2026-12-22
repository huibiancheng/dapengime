#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""在留出语料上评估 word_bigram.bin / word_trigram.bin 的覆盖率。

统计方式与构建脚本一致：用 data/lexicon.txt 做 unigram 分词，取相邻词对与
相邻三词，查 48 位 FNV-1a 哈希是否在表里；按词对在留出集里的出现次数分桶，
看「常见搭配」和「中低频搭配」分别覆盖得怎么样。

用法：
  python3 tools/eval_ngram.py --corpus ~/.cache/dapengime/lccc_valid.txt \
      --bigram data/word_bigram.bin --trigram data/word_trigram.bin
"""

import argparse
import collections
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_word_bigram as bw


def load_hashes(path):
    b = open(path, "rb").read()
    magic, ver, n = struct.unpack("<III", b[:12])
    return {int.from_bytes(b[12 + i * 8:12 + i * 8 + 6], "little") for i in range(n)}, n


def main():
    ap = argparse.ArgumentParser(description="评估 ngram 表在留出语料上的覆盖率")
    ap.add_argument("--corpus", nargs="+", required=True)
    ap.add_argument("--bigram", default="data/word_bigram.bin")
    ap.add_argument("--trigram", default="data/word_trigram.bin")
    ap.add_argument("--lexicon", default="data/lexicon.txt")
    ap.add_argument("--max-chars", type=int, default=0)
    args = ap.parse_args()

    big, nbig = load_hashes(args.bigram)
    tri, ntri = load_hashes(args.trigram)
    vocab = bw.load_lexicon(args.lexicon, 4)
    cjk_re = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]+")

    def hp(a, b):
        return bw.fnv1a64(a.encode() + b"\x01" + b.encode()) & bw.HASH48_MASK

    def ht(a, b, c):
        return bw.fnv1a64(a.encode() + b"\x01" + b.encode() + b"\x01" + c.encode()) & bw.HASH48_MASK

    words = []
    wid = {}
    freq = collections.Counter()
    pairs = collections.Counter()
    triples = collections.Counter()
    nchars = 0
    for path in args.corpus:
        with open(path, encoding="utf-8", errors="ignore") as f:
            for line in f:
                for run in cjk_re.findall(line):
                    if len(run) < 2:
                        continue
                    nchars += len(run)
                    seq = []
                    for tok in bw.segment_run(run, vocab, 4, 100.0, 350.0):
                        i = wid.get(tok)
                        if i is None:
                            i = len(words)
                            wid[tok] = i
                            words.append(tok)
                        freq[i] += 1
                        seq.append(i)
                    for k in range(len(seq) - 1):
                        pairs[(seq[k], seq[k + 1])] += 1
                    for k in range(len(seq) - 2):
                        triples[(seq[k], seq[k + 1], seq[k + 2])] += 1
                    if args.max_chars and nchars >= args.max_chars:
                        break
                if args.max_chars and nchars >= args.max_chars:
                    break
            if args.max_chars and nchars >= args.max_chars:
                break

    total_tok = sum(freq.values())
    print("留出集：%d 汉字 / %d token / %d 种词" % (nchars, total_tok, len(words)))
    print("表规模：bigram %d 条，trigram %d 条" % (nbig, ntri))

    def report(name, cnts, hit_fn, hitset):
        tot = sum(cnts.values())
        if tot == 0:
            return
        hit = sum(c for k, c in cnts.items() if hit_fn(*(words[i] for i in k)) in hitset)
        print("%s 整体命中 %d/%d = %.2f%%" % (name, hit, tot, hit / tot * 100))
        for k in (2, 5, 10, 20):
            sub = {p: c for p, c in cnts.items() if c >= k}
            if not sub:
                continue
            s = sum(sub.values())
            hh = sum(c for p, c in sub.items() if hit_fn(*(words[i] for i in p)) in hitset)
            print("  出现≥%d次：覆盖 %d 种 / 占总量 %.1f%%，命中 %.2f%%"
                  % (k, len(sub), s / tot * 100, hh / s * 100))
        # 按参与词的词频排名分桶（看高频词与低频词的覆盖差异）
        rank = {i: r for r, (i, _) in enumerate(freq.most_common())}
        for lim in (1000, 5000, 15000, 50000):
            sub = {p: c for p, c in cnts.items() if all(rank.get(i, 10**9) < lim for i in p)}
            if not sub:
                continue
            s = sum(sub.values())
            hh = sum(c for p, c in sub.items() if hit_fn(*(words[i] for i in p)) in hitset)
            print("  词都在前 %d 名：占总量 %.1f%%，命中 %.2f%%"
                  % (lim, s / tot * 100, hh / s * 100))

    report("bigram", pairs, hp, big)
    report("trigram", triples, ht, tri)


if __name__ == "__main__":
    main()

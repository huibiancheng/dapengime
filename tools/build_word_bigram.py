#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从开源中文语料挖"词级 bigram"，给声母整句/全拼整句做上下文加分。

背景：字级种子（build_bigram.py）只能管"两个单字相邻"的位置，遇到
"中国人们 / 中国人民"这种多字词之间的同音歧义就无能为力。词级 bigram
用真实语料统计"前词→后词"的搭配强度，补上这一层。

统计口径：
  1. 用词典（lexicon.txt）对语料做 unigram 最大概率分词（只当分词器用）；
  2. 统计相邻词对 (a, b) 的共现次数；
  3. 打分用 PMI（点互信息）再按次数收缩：
         pmi   = log10(c_ab * N / (c_a * c_b))
         score = pmi * c_ab / (c_ab + SHIFT)
     只保留 score > 0 的词对——运行时"命中就加分，没命中不加不减"，
     所以表里只该有"确实常搭配"的组合。高频但无搭配关系的词对
     （的+时候之外的大量组合）PMI 接近 0，不会挤进来。

产物 word_bigram.bin 布局 v2（运行时 mmap + 二分查找）：
  [u32 magic 'WDBG'][u32 version=2][u32 count]
  [count x {u8 hash48[6], u16 score_q}]，按 48 位 hash 升序
pair_hash = FNV-1a 64(前词 UTF-8 + 0x01 + 后词 UTF-8)，取低 48 位（4.9 万 vs
13.8 万条时碰撞概率 < 1e-4，构建时会检测，撞了就报错）；score_q = round(score*8192)
存 u16——原来 u64+f32 这 12 字节是纯随机数，gzip 只能压到 96%，纯属白占空间。

加 --tri-out 时同时输出 word_trigram.bin（magic 'WDTG'，记录同款 8 字节）：
  hash = FNV-1a 64(a + 0x01 + b + 0x01 + c)，与 core 的 hash_triple 对齐；
  score 用条件 PMI：log10(c_abc * c_b / (c_ab * c_bc)) 再按次数收缩。
  trigram 只给整句 n-best 重排用，不进 DP，所以统计口径比 bigram 更严
  （只收前 --tri-top 高频词参与的）。

用法示例：
  # 中文维基（CC BY-SA 3.0）前 30M 字
  python3 tools/build_word_bigram.py \
      --corpus ~/.cache/dapengime/wiki_cn_prefix.json \
      --lexicon data/lexicon.txt --out data/word_bigram.bin

  # 混合语料 + 同时构建三元表
  python3 tools/build_word_bigram.py --corpus wiki.json lccc.txt \
      --out data/word_bigram.bin --tri-out data/word_trigram.bin

  # 自己的纯文本语料（每行一段即可）
  python3 tools/build_word_bigram.py --corpus my.txt --format text
"""

import argparse
import io
import json
import math
import os
import struct
import sys
from array import array
from collections import Counter

WDBG_MAGIC = 0x47424457          # 小端写出即 "WDBG"（词级 bigram）
WDTG_MAGIC = 0x47544457          # 小端写出即 "WDTG"（词级 trigram）
WUNI_MAGIC = 0x494E5557          # 小端写出即 "WUNI"（词频 unigram）
WDBG_VERSION = 2                 # 6 字节 hash48 + u16 量化分数
HASH48_MASK = (1 << 48) - 1
SCORE_SCALE = 8192.0
SCORE_Q_MAX = 65535
FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211

def fnv1a64(data):
    h = FNV_OFFSET
    for b in data:
        h ^= b
        h = (h * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return h


def is_cjk(ch):
    o = ord(ch)
    return (0x4E00 <= o <= 0x9FFF or 0x3400 <= o <= 0x4DBF
            or 0xF900 <= o <= 0xFAFF)


# ---------------------------------------------------------------- 语料读取

def iter_json_texts(path):
    """从 JSON/JSONL 语料里抽正文。

    兼容两种形态：
      - 整个文件是一个 JSON 数组（维基数据集），每个对象带 completion/text；
      - 每行一个 JSON 对象。
    只做"找键 → 找字符串"的流式扫描，坏尾（下载截断）自动丢弃。
    """
    with io.open(path, encoding="utf-8", errors="ignore") as f:
        data = f.read()
    # 只挑文件中真实存在的一个正文字段；每轮都搜全部键会让扫描退化成 O(n^2)
    keys = ['"completion"', '"text"', '"content"']
    key = None
    for k in keys:
        if data.find(k) >= 0:
            key = k
            break
    if key is None:
        return
    pos = 0
    while True:
        best = data.find(key, pos)
        if best < 0:
            return
        p = data.find(":", best + len(key))
        if p < 0:
            return
        p += 1
        while p < len(data) and data[p] in " \t\r\n":
            p += 1
        if p >= len(data) or data[p] != '"':
            pos = best + len(key)
            continue
        q = p + 1
        while q < len(data):
            c = data[q]
            if c == "\\":
                q += 2
                continue
            if c == '"':
                break
            q += 1
        if q >= len(data):
            return                       # 截断的最后一条，丢弃
        try:
            yield json.loads(data[p:q + 1])
        except Exception:
            pass
        pos = q + 1


def iter_corpus_texts(paths, fmt, max_chars):
    """按需产出文本段，累计汉字数达到 max_chars 就停。"""
    total = 0
    for path in paths:
        use_json = fmt == "json" or (fmt == "auto" and path.endswith(".json"))
        if use_json:
            it = iter_json_texts(path)
        else:
            def _lines(p=path):
                with io.open(p, encoding="utf-8", errors="ignore") as f:
                    for line in f:
                        yield line
            it = _lines()
        for text in it:
            if not text:
                continue
            total += sum(1 for ch in text if is_cjk(ch))
            yield text
            if max_chars and total >= max_chars:
                return


# ---------------------------------------------------------------- 分词

def load_lexicon(path, max_word_len):
    """词 -> 权重（100*log10 词频量级）。只收不超过 max_word_len 的词。"""
    vocab = {}
    with io.open(path, encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 3:
                continue
            word = parts[1]
            if not word or len(word) > max_word_len:
                continue
            try:
                w = float(parts[2])
            except ValueError:
                continue
            # 同一词条可能重复，取较大权重
            if w > vocab.get(word, -1e9):
                vocab[word] = w
    return vocab


def segment_run(s, vocab, max_word_len, seg_cost, single_pen):
    """对一段纯汉字做 unigram 最大概率分词，返回词列表。

    单字的词典权重是"字频"，多字词是"词频"，量纲不可直接比——不压住单字
    的话"中|国"永远赢过"中国"。single_pen 就是补这个差价。"""
    n = len(s)
    best = [0.0] * (n + 1)
    back = [1] * (n + 1)
    for i in range(1, n + 1):
        maxl = max_word_len if max_word_len < i else i
        bestv = -1e18
        bi = 1
        for l in range(1, maxl + 1):
            w = vocab.get(s[i - l:i])
            if w is None:
                if l != 1:
                    continue
                w = 150.0            # 词典外单字给一个中等字频，保证总能切
            if l == 1:
                w -= single_pen
            v = best[i - l] + w - seg_cost
            if v > bestv:
                bestv = v
                bi = l
        best[i] = bestv
        back[i] = bi
    out = []
    i = n
    while i > 0:
        l = back[i]
        out.append(s[i - l:i])
        i -= l
    out.reverse()
    return out


def tokenize_corpus(paths, fmt, vocab, max_word_len, max_chars, seg_cost,
                    single_pen):
    """第一遍：分词并把 token 存成 id 序列（-1 为段边界）。

    返回 (seq, counts)：counts[id] 是词频；id 与词字符串的映射通过 words 列表。
    """
    import re
    cjk_re = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]+")
    word_id = {}
    words = []
    counts = array("q")
    seq = array("i")
    for text in iter_corpus_texts(paths, fmt, max_chars):
        for run in cjk_re.findall(text):
            if len(run) < 2:
                continue
            for tok in segment_run(run, vocab, max_word_len, seg_cost,
                                   single_pen):
                i = word_id.get(tok)
                if i is None:
                    i = len(words)
                    word_id[tok] = i
                    words.append(tok)
                    counts.append(0)
                counts[i] += 1
                seq.append(i)
            seq.append(-1)
    return seq, words, counts


# ---------------------------------------------------------------- 统计与写盘

def count_pairs(seq, counts, vocab_top, tri_top=0, triples=None):
    """第二遍：只统计高频词之间的词对，控制内存。

    tri_top > 0 时同时统计三元组（只收前 tri_top 高频词参与的），
    三元表只给整句 n-best 重排用，所以口径可以比二元更严。
    """
    nwords = len(counts)
    if nwords == 0:
        return Counter(), 0
    order = sorted(range(nwords), key=lambda i: -counts[i])[:vocab_top]
    allowed = set(order)
    tri_allowed = set(order[:tri_top]) if tri_top > 0 else allowed
    pairs = Counter()
    total = 0
    prev = -1
    prev2 = -1
    for cur in seq:
        if cur < 0:
            prev = prev2 = -1
            continue
        if prev >= 0 and prev in allowed and cur in allowed:
            pairs[prev * nwords + cur] += 1
            total += 1
        if triples is not None and prev2 >= 0 and prev in tri_allowed \
                and prev2 in tri_allowed and cur in tri_allowed:
            triples[(prev2 * nwords + prev) * nwords + cur] += 1
        prev2 = prev
        prev = cur
    return pairs, total


def build_scores(words, counts, pairs, total, min_count, shift):
    """词对 -> (score, count)，只留 score>0 的搭配。"""
    import math
    nwords = len(counts)
    out = {}
    logn = math.log10(total) if total > 0 else 0.0
    for key, c_ab in pairs.items():
        if c_ab < min_count:
            continue
        a, b = divmod(key, nwords)
        ca = counts[a]
        cb = counts[b]
        if ca <= 0 or cb <= 0:
            continue
        pmi = math.log10(c_ab) + logn - math.log10(ca) - math.log10(cb)
        score = pmi * (c_ab / (c_ab + shift))
        if score <= 0.0:
            continue
        out[(words[a], words[b])] = (score, c_ab)
    return out


def build_tri_scores(words, counts, pairs, triples, min_count, shift):
    """三元组 -> (score, count)，只留 score>0 的搭配。

    打分用条件 PMI，而不是"三词独立"的 PMI：

        pmi   = log10( c_abc * c_b / (c_ab * c_bc) )
        score = pmi * c_abc / (c_abc + shift)

    条件 PMI 衡量的是：已经看到前一个词时，再多给一个前词，当前词
    好预测了多少（P(c|a,b) / P(c|b)）。三词独立 PMI 会随词频整体放大，
    低频组合也能刷出高分；条件 PMI 只认"多出来的那点信息"，
    正好对应 n-best 重排要区分的「现在|机电|了 vs 现在|几点|了」。
    """
    import math
    nwords = len(counts)
    out = {}
    for key, c_abc in triples.items():
        if c_abc < min_count:
            continue
        # key = (prev2 * nwords + prev) * nwords + cur
        rest, c = divmod(key, nwords)
        a, b = divmod(rest, nwords)
        c_b = counts[b]
        c_ab = pairs.get(a * nwords + b, 0)
        c_bc = pairs.get(b * nwords + c, 0)
        if c_b <= 0 or c_ab <= 0 or c_bc <= 0:
            continue
        pmi = (math.log10(c_abc) + math.log10(c_b)
               - math.log10(c_ab) - math.log10(c_bc))
        score = pmi * (c_abc / (c_abc + shift))
        if score <= 0.0:
            continue
        out[(words[a], words[b], words[c])] = (score, c_abc)
    return out


def _compact_recs(recs):
    """[(u64 hash, score)] -> 按 hash48 升序的 [(u64 hash48, u16 qscore)]，检查截断碰撞。"""
    out = []
    for h, score in recs:
        q = int(round(score * SCORE_SCALE))
        if q < 0:
            q = 0
        elif q > SCORE_Q_MAX:
            sys.stdout.write("警告: 分数 %.3f 超出 u16 量化上限，已截断\n" % score)
            q = SCORE_Q_MAX
        out.append((h & HASH48_MASK, q))
    out.sort(key=lambda r: r[0])
    for i in range(1, len(out)):
        if out[i][0] == out[i - 1][0]:
            raise RuntimeError("48 位 hash 截断碰撞: %x，请增加哈希位宽" % out[i][0])
    return out


def _write_compact(path, magic, recs):
    compact = _compact_recs(recs)
    with open(path, "wb") as f:
        f.write(struct.pack("<III", magic, WDBG_VERSION, len(compact)))
        for h, q in compact:
            f.write(h.to_bytes(6, "little"))
            f.write(struct.pack("<H", q))
    return len(compact)


def write_bin(path, items, max_pairs):
    """items: {(a,b): (score, count)}。按次数裁剪后按 hash48 升序写盘。"""
    ranked = sorted(items.items(), key=lambda kv: (-kv[1][1], -kv[1][0]))
    if max_pairs and len(ranked) > max_pairs:
        ranked = ranked[:max_pairs]
    recs = []
    for (a, b), (score, _c) in ranked:
        h = fnv1a64(a.encode("utf-8") + b"\x01" + b.encode("utf-8"))
        recs.append((h, score))
    n = _write_compact(path, WDBG_MAGIC, recs)
    return n, len(ranked)


def write_bin_tri(path, items, max_triples):
    """items: {(a,b,c): (score, count)}。按次数裁剪后按 hash48 升序写盘。

    格式与 word_bigram.bin 同款，只有 magic 不同（WDTG）；hash 与运行时
    WordBigram::hash_triple 对齐：FNV-1a64(a + '\\x01' + b + '\\x01' + c)。
    """
    ranked = sorted(items.items(), key=lambda kv: (-kv[1][1], -kv[1][0]))
    if max_triples and len(ranked) > max_triples:
        ranked = ranked[:max_triples]
    recs = []
    for (a, b, c), (score, _cnt) in ranked:
        h = fnv1a64(a.encode("utf-8") + b"\x01" + b.encode("utf-8")
                    + b"\x01" + c.encode("utf-8"))
        recs.append((h, score))
    n = _write_compact(path, WDTG_MAGIC, recs)
    return n, len(ranked)


def write_bin_uni(path, words, counts):
    """词频 unigram：hash48 = FNV-1a64(词 UTF-8)，score = log10(出现次数)。

    与 word_bigram.bin 同款紧凑格式，整句解码优先用它替代词典里的旧词频；
    查不到的词回退到词典权重。
    """
    recs = [(fnv1a64(w.encode("utf-8")), math.log10(c))
            for w, c in zip(words, counts) if c > 0]
    n = _write_compact(path, WUNI_MAGIC, recs)
    return n


def main():
    ap = argparse.ArgumentParser(
        description="从中文语料构建词级 bigram（word_bigram.bin）")
    ap.add_argument("--corpus", nargs="+", required=True,
                    help="语料文件，可多个；JSON 自动抽正文")
    ap.add_argument("--format", choices=["auto", "json", "text"], default="auto",
                    help="语料格式，默认按扩展名判断")
    ap.add_argument("--lexicon", default="data/lexicon.txt",
                    help="分词词典（默认 data/lexicon.txt）")
    ap.add_argument("--out", default="data/word_bigram.bin",
                    help="输出二进制（默认 data/word_bigram.bin）")
    ap.add_argument("--max-chars", type=int, default=30000000,
                    help="最多读多少汉字，控制内存与耗时（默认 3 千万）")
    ap.add_argument("--max-word-len", type=int, default=4,
                    help="分词用的最长词长（默认 4）")
    ap.add_argument("--seg-cost", type=float, default=100.0,
                    help="分词每多一段的成本（默认 100，约 1 个 log10）")
    ap.add_argument("--single-pen", type=float, default=350.0,
                    help="分词时单字的字频惩罚，弥补字频/词频量纲差（默认 350）")
    ap.add_argument("--vocab-top", type=int, default=150000,
                    help="只统计词频前 N 的词构成的词对（默认 15 万）")
    ap.add_argument("--min-count", type=int, default=20,
                    help="词对最少共现次数（默认 20）")
    ap.add_argument("--shift", type=float, default=10.0,
                    help="PMI 置信度收缩：c/(c+shift)（默认 10）")
    ap.add_argument("--max-pairs", type=int, default=1200000,
                    help="最多保留多少个词对（默认 120 万）")
    ap.add_argument("--tri-out", default="",
                    help="三元搭配表输出（word_trigram.bin）；留空则不构建")
    ap.add_argument("--uni-out", default="",
                    help="词频 unigram 输出（word_unigram.bin）；留空则不构建")
    ap.add_argument("--tri-top", type=int, default=15000,
                    help="三元组只统计词频前 N 的词（默认 1.5 万，比 bigram 严）")
    ap.add_argument("--tri-min-count", type=int, default=8,
                    help="三元组最少共现次数（默认 8，比 bigram 的 20 更松，但次数收缩在打分里做）")
    ap.add_argument("--tri-shift", type=float, default=10.0,
                    help="三元条件 PMI 置信度收缩：c/(c+shift)（默认 10）")
    ap.add_argument("--max-triples", type=int, default=800000,
                    help="最多保留多少个三元组（默认 80 万）")
    ap.add_argument("--probe", default="中国 人民,中国 人们,的 时候",
                    help="构建后打印这些词对的分数，用逗号分隔")
    ap.add_argument("--probe-tri", default="现在 几点 了,明天 见 吧,这是 我 的",
                    help="构建后打印这些三元组的分数（三个词用空格分隔，逗号分隔多条）")
    args = ap.parse_args()

    for p in args.corpus:
        if not os.path.exists(p):
            sys.stderr.write("语料不存在: %s\n" % p)
            return 1

    sys.stdout.write("读取词典: %s\n" % args.lexicon)
    vocab = load_lexicon(args.lexicon, args.max_word_len)
    sys.stdout.write("分词词表: %d 条（≤%d 字）\n" % (len(vocab), args.max_word_len))

    sys.stdout.write("第一遍分词（上限 %d 汉字）...\n" % args.max_chars)
    seq, words, counts = tokenize_corpus(
        args.corpus, args.format, vocab, args.max_word_len,
        args.max_chars, args.seg_cost, args.single_pen)
    total_tokens = len(seq) - sum(1 for x in seq if x < 0)
    sys.stdout.write("token %d，不同词 %d\n" % (total_tokens, len(words)))

    if args.uni_out:
        nrec_u = write_bin_uni(args.uni_out, words, counts)
        sys.stdout.write("已生成: %s（%d 词，%.1f MB）\n"
                         % (args.uni_out, nrec_u,
                            os.path.getsize(args.uni_out) / 1048576.0))

    sys.stdout.write("第二遍统计词对（前 %d 词）%s...\n"
                     % (args.vocab_top,
                        " + 三元组（前 %d 词）" % args.tri_top if args.tri_out else ""))
    triples = Counter() if args.tri_out else None
    pairs, total_pairs = count_pairs(seq, counts, args.vocab_top,
                                     args.tri_top if args.tri_out else 0,
                                     triples)
    sys.stdout.write("不同词对 %d，参与统计的相邻对 %d\n"
                     % (len(pairs), total_pairs))
    if triples is not None:
        sys.stdout.write("不同三元组 %d\n" % len(triples))

    sys.stdout.write("计算 PMI...\n")
    scores = build_scores(words, counts, pairs, total_pairs,
                          args.min_count, args.shift)
    sys.stdout.write("正搭配词对 %d\n" % len(scores))

    nrec, kept = write_bin(args.out, scores, args.max_pairs)
    size = os.path.getsize(args.out)
    sys.stdout.write("已生成: %s（%d 条，%.1f MB）\n"
                     % (args.out, nrec, size / 1048576.0))

    # 抽查：按 score 排序的头部 + 用户指定词对
    top = sorted(scores.items(), key=lambda kv: -kv[1][0])[:10]
    if top:
        sys.stdout.write("最强搭配:\n")
        for (a, b), (s, c) in top:
            sys.stdout.write("  %s|%s  score=%.2f count=%d\n" % (a, b, s, c))
    for item in args.probe.split(","):
        parts = item.strip().split()
        if len(parts) != 2:
            continue
        hit = scores.get((parts[0], parts[1]))
        if hit:
            sys.stdout.write("  抽查 %s|%s score=%.2f count=%d\n"
                             % (parts[0], parts[1], hit[0], hit[1]))
        else:
            sys.stdout.write("  抽查 %s|%s 未收录\n" % (parts[0], parts[1]))

    if args.tri_out:
        sys.stdout.write("计算三元条件 PMI...\n")
        tri_scores = build_tri_scores(words, counts, pairs, triples,
                                      args.tri_min_count, args.tri_shift)
        sys.stdout.write("正搭配三元组 %d\n" % len(tri_scores))
        nrec_t, kept_t = write_bin_tri(args.tri_out, tri_scores,
                                       args.max_triples)
        size_t = os.path.getsize(args.tri_out)
        sys.stdout.write("已生成: %s（%d 条，%.1f MB）\n"
                         % (args.tri_out, nrec_t, size_t / 1048576.0))
        top3 = sorted(tri_scores.items(), key=lambda kv: -kv[1][0])[:10]
        if top3:
            sys.stdout.write("最强三元搭配:\n")
            for (a, b, c), (s, n) in top3:
                sys.stdout.write("  %s|%s|%s  score=%.2f count=%d\n"
                                 % (a, b, c, s, n))
        for item in args.probe_tri.split(","):
            parts = item.strip().split()
            if len(parts) != 3:
                continue
            hit = tri_scores.get((parts[0], parts[1], parts[2]))
            if hit:
                sys.stdout.write("  三元抽查 %s|%s|%s score=%.2f count=%d\n"
                                 % (parts[0], parts[1], parts[2],
                                    hit[0], hit[1]))
            else:
                sys.stdout.write("  三元抽查 %s|%s|%s 未收录\n"
                                 % (parts[0], parts[1], parts[2]))
    return 0


if __name__ == "__main__":
    sys.exit(main())

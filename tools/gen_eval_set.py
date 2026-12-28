#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成离线评测集（P0 评测基线，输入配对 + gold 全部来自真实留出语料）。

做什么
------
1. 从留出语料（默认 ~/dev/corpus/holdout/lccc_valid.txt，LCCC valid 60.8 万字，
   没有参与任何词典/ngram 统计）里筛出 3~10 字纯汉字句子，固定种子抽 N 句；
2. 用 pypinyin（与 dapengime 同一套 v 表示 ü）转成 4 种输入：
     full   ：全拼串联            womenmingtianquchi
     abbrev ：逐音节首字母         wmtq
     mixed  ：前一半音节全拼 + 后一半首字母  womenmtq
     typo   ：全拼随机 1 处邻键错   womemmingtianquchi
   并记录上一句原文（截尾 30 字）作为左上下文；
3. 另从留出语料分词结果里抽 2~4 字高频词，做成词级候选评测用例
   （输入 = 词典里该词的某个全拼键，gold = 该词），用于测 top-1 / top-9 覆盖。

注意：需要 pypinyin，建议用仓库虚拟环境：
  .venv-corpus/bin/python tools/gen_eval_set.py

输出
----
  eval/eval_set.jsonl  每行 {"id","text","context","full","abbrev","mixed","typo","typo_pos"}
  eval/eval_words.tsv  每行 "py\\tword\\tholdout_count"
"""

import argparse
import hashlib
import json
import os
import random
import re
import sys

CJK_RE = re.compile(r"^[\u4e00-\u9fff]+$")
CJK_RUN = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]+")

QWERTY_ROWS = ("qwertyuiop", "asdfghjkl", "zxcvbnm")
NEIGHBORS = {}
for row in QWERTY_ROWS:
    for i, ch in enumerate(row):
        ns = []
        if i > 0:
            ns.append(row[i - 1])
        if i + 1 < len(row):
            ns.append(row[i + 1])
        NEIGHBORS[ch] = ns


def stable_seed(*parts):
    h = hashlib.sha256(":".join(parts).encode("utf-8")).hexdigest()
    return int(h[:12], 16)


def to_syllables(text):
    from pypinyin import pinyin, Style
    return [s[0] for s in pinyin(text, style=Style.NORMAL)]


def neighbors_of(ch):
    return NEIGHBORS.get(ch, [])


def make_typo(py, case_id):
    """把一个字母换成水平相邻键，返回 (typo_py, pos)。"""
    rng = random.Random(stable_seed("typo", case_id, py))
    positions = list(range(len(py)))
    rng.shuffle(positions)
    for pos in positions:
        ch = py[pos]
        cand = neighbors_of(ch)
        if not cand:
            continue
        rep = cand[rng.randrange(len(cand))]
        if rep == ch:
            continue
        out = py[:pos] + rep + py[pos + 1:]
        if out != py:
            return out, pos
    raise RuntimeError("无法为 %s 生成 typo" % py)


def make_mixed(syllables):
    n = len(syllables)
    if n < 2:
        return "".join(syllables)
    k = max(1, n // 2)
    while k > 0:
        mixed = "".join(syllables[:k]) + "".join(s[0] for s in syllables[k:])
        full = "".join(syllables)
        if mixed != full and len(mixed) >= 2:
            return mixed
        k -= 1
    return "".join(syllables)


def load_word_pys(lexicon_path, max_len=4):
    """word -> [(py, weight), ...]，只收 2..max_len 字。"""
    out = {}
    with open(lexicon_path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("#"):
                continue
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 3:
                continue
            py, word, wt = parts[0], parts[1], parts[2]
            if not (2 <= len(word) <= max_len):
                continue
            if not CJK_RE.match(word) or not py.isalpha() or not py.islower():
                continue
            try:
                w = float(wt)
            except ValueError:
                continue
            out.setdefault(word, []).append((py, w))
    return out


def build_word_cases(holdout_lines, lexicon_path, limit):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import build_word_bigram as bw

    vocab = bw.load_lexicon(lexicon_path, 4)
    word_pys = load_word_pys(lexicon_path, 4)

    from collections import Counter
    counts = Counter()
    for line in holdout_lines:
        for run in CJK_RUN.findall(line):
            if len(run) < 2:
                continue
            for tok in bw.segment_run(run, vocab, 4, 100.0, 350.0):
                if 2 <= len(tok) <= 4 and tok in word_pys:
                    counts[tok] += 1

    cases = []
    for word, cnt in counts.most_common(limit * 3):
        if cnt < 2:
            break
        pys = word_pys[word]
        # 优先用 pypinyin 的常用读法（若词典里有这个键），否则取权重最高的键
        try:
            pref = "".join(to_syllables(word))
        except Exception:
            pref = ""
        chosen = None
        for py, wt in pys:
            if py == pref:
                chosen = py
                break
        if chosen is None:
            chosen = sorted(pys, key=lambda kv: (-kv[1], kv[0]))[0][0]
        cases.append((chosen, word, cnt))
        if len(cases) >= limit:
            break
    return cases


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap.add_argument("--holdout", default=os.path.expanduser("~/dev/corpus/holdout/lccc_valid.txt"))
    ap.add_argument("--lexicon", default=os.path.join(root, "data", "lexicon.txt"))
    ap.add_argument("--out", default=os.path.join(root, "eval", "eval_set.jsonl"))
    ap.add_argument("--words-out", default=os.path.join(root, "eval", "eval_words.tsv"))
    ap.add_argument("--limit", type=int, default=1000, help="句子条数")
    ap.add_argument("--word-limit", type=int, default=500, help="词级用例条数")
    ap.add_argument("--seed", type=int, default=20261228)
    ap.add_argument("--min-chars", type=int, default=3)
    ap.add_argument("--max-chars", type=int, default=10)
    args = ap.parse_args()

    if not os.path.exists(args.holdout):
        sys.stderr.write("找不到留出语料: %s\n" % args.holdout)
        return 1

    with open(args.holdout, encoding="utf-8") as f:
        raw_lines = [ln.strip() for ln in f]

    eligible = []
    for i, line in enumerate(raw_lines):
        if not line or len(line) > args.max_chars or len(line) < args.min_chars:
            continue
        if not CJK_RE.match(line):
            continue
        eligible.append((i, line))
    if not eligible:
        sys.stderr.write("留出语料里没有符合条件的句子\n")
        return 1

    rng = random.Random(args.seed)
    if args.limit < len(eligible):
        picked = sorted(rng.sample(range(len(eligible)), args.limit))
    else:
        picked = list(range(len(eligible)))

    cases = []
    for n, idx in enumerate(picked, 1):
        src_i, text = eligible[idx]
        syllables = to_syllables(text)
        full = "".join(syllables)
        if not full.isalpha() or not full.islower() or not (4 <= len(full) <= 32):
            continue
        abbrev = "".join(s[0] for s in syllables)
        mixed = make_mixed(syllables)
        typo, typo_pos = make_typo(full, "s%04d" % n)
        ctx_src = raw_lines[src_i - 1] if src_i > 0 else ""
        ctx_src = ctx_src.strip()
        context = ctx_src[-30:] if ctx_src else ""
        cases.append({
            "id": "s%04d" % n,
            "text": text,
            "context": context,
            "full": full,
            "abbrev": abbrev,
            "mixed": mixed,
            "typo": typo,
            "typo_pos": typo_pos,
        })

    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        for c in cases:
            f.write(json.dumps(c, ensure_ascii=False) + "\n")

    word_cases = build_word_cases([ln for ln in raw_lines if ln], args.lexicon,
                                  args.word_limit) if args.word_limit > 0 else []
    os.makedirs(os.path.dirname(args.words_out), exist_ok=True)
    with open(args.words_out, "w", encoding="utf-8") as f:
        f.write("#py\tword\tholdout_count\n")
        for py, word, cnt in word_cases:
            f.write("%s\t%s\t%d\n" % (py, word, cnt))

    lens = {}
    for c in cases:
        n = len(c["text"])
        lens[n] = lens.get(n, 0) + 1
    print("句子评测集: %d 句（留出候选 %d 句，种子 %d）→ %s" %
          (len(cases), len(eligible), args.seed, args.out))
    print("  句长分布: " + ", ".join("%d字:%d" % kv for kv in sorted(lens.items())))
    print("  示例: %s -> full=%s abbrev=%s mixed=%s typo=%s" %
          (cases[0]["text"], cases[0]["full"], cases[0]["abbrev"],
           cases[0]["mixed"], cases[0]["typo"]) if cases else "")
    print("词级评测集: %d 条 → %s" % (len(word_cases), args.words_out))
    if word_cases:
        print("  示例: %s <- %s (留出频次 %d)" % (word_cases[0][0], word_cases[0][1], word_cases[0][2]))
    return 0


if __name__ == "__main__":
    sys.exit(main())

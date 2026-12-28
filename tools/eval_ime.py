#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P0 评测基线：在留出评测集上量化候选精度（top-1/top-5/MRR/选词按键）。

前置：
  eval/eval_set.jsonl + eval/eval_words.tsv（tools/gen_eval_set.py 生成）
  build/eval_ime（本脚本自动按带神经重排的方式编译 tools/eval_ime.cpp）

流程：
  1. 把 eval_set.jsonl 展开成 4 种输入 × 是否带上文 的 cases；
  2. 调 build/eval_ime 批量查询真实引擎（ime_query_unified / ime_query / 整句 n-best）；
  3. 计算分模式、分句长指标，做误差归因（A 召回 / B 判别 / C 短路 / D 词表读音），
     写出 docs/EVAL_BASELINE.md。

用法：
  python3 tools/eval_ime.py                # 跑全量并重写 docs/EVAL_BASELINE.md
  python3 tools/eval_ime.py --no-context   # 只跑不带上文（更快）
  python3 tools/eval_ime.py --rebuild      # 强制重新编译 build/eval_ime
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from collections import defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CORE_SRCS = [
    "ime_fst", "ime_core", "ime_session", "ime_t9", "ime_emoji", "ime_english",
    "ime_pro", "ime_user_trie", "ime_config", "ime_tables", "ime_fuzzy",
    "ime_sentence", "ime_query", "ime_query_t9", "ime_rerank",
]
MODES = ("full", "abbrev", "mixed", "typo")
MODE_LABELS = {
    "full": "全拼",
    "abbrev": "简拼",
    "mixed": "混拼",
    "typo": "全拼+1处邻键错",
}


def find_ort():
    inc = None
    libdir = None
    repo_inc = os.path.join(ROOT, "platforms", "android", "app", "src", "main",
                            "cpp", "onnxruntime", "include")
    for p in ("/usr/include", "/tmp/ort-dev/usr/include",
              os.path.expanduser("~/ort-dev/usr/include"), repo_inc):
        if os.path.exists(os.path.join(p, "onnxruntime", "onnxruntime_cxx_api.h")):
            inc = p
            break
    for p in ("/usr/lib/x86_64-linux-gnu", "/tmp/ort-dev/usr/lib/x86_64-linux-gnu",
              "/tmp/ort-dev/usr/lib"):
        if os.path.exists(os.path.join(p, "libonnxruntime.so.1.32")):
            libdir = p
            break
    return inc, libdir


def ensure_binary(rebuild=False):
    exe = os.path.join(ROOT, "build", "eval_ime")
    srcs = [os.path.join(ROOT, "tools", "eval_ime.cpp")]
    srcs += [os.path.join(ROOT, "core", "src", s + ".cpp") for s in CORE_SRCS]
    srcs += [os.path.join(ROOT, "core", "include", f)
             for f in os.listdir(os.path.join(ROOT, "core", "include"))]
    if not rebuild and os.path.exists(exe):
        mt = os.path.getmtime(exe)
        if all(os.path.getmtime(s) <= mt for s in srcs if os.path.exists(s)):
            return exe

    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
    inc, libdir = find_ort()
    cmd = ["g++", "-std=c++17", "-O2", "-pthread"]
    if inc and libdir:
        cmd += ["-DDAPENGIME_HAVE_RERANK", "-I" + inc]
    elif os.environ.get("DAPENG_EVAL_NO_RERANK") == "1":
        sys.stderr.write("警告: 未找到 onnxruntime，按 DAPENG_EVAL_NO_RERANK=1 不启用神经重排\n")
    else:
        sys.exit("错误: 未找到 onnxruntime 头/库，拒绝编译无重排的 eval_ime"
                 "（结果与基线不可比）。先跑 tools/fetch_onnxruntime.sh 补齐头文件，"
                 "或设 DAPENG_EVAL_NO_RERANK=1 强行跳过。")
    cmd += ["-I" + os.path.join(ROOT, "core", "include"),
            os.path.join(ROOT, "tools", "eval_ime.cpp")]
    cmd += [os.path.join(ROOT, "core", "src", s + ".cpp") for s in CORE_SRCS]
    if inc and libdir:
        cmd += ["-L" + libdir, "-l:libonnxruntime.so.1.32", "-Wl,-rpath," + libdir]
    cmd += ["-o", exe]
    print("编译 eval_ime ...", flush=True)
    subprocess.run(cmd, check=True)
    return exe


def load_lexicon_word_pys(path):
    """word -> set(pinyin keys)，供 lex_can_spell 判定词表能否拼出 gold。"""
    data = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("#"):
                continue
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 3:
                continue
            py, word = parts[0], parts[1]
            s = data.get(word)
            if s is None:
                data[word] = {py}
            else:
                s.add(py)
    return data


def lex_can_spell(gold, py, word2pys, cache):
    key = (gold, py)
    if key in cache:
        return cache[key]
    n, m = len(gold), len(py)
    # 状态用 set of (字符位置, 拼音位置)
    states = {(0, 0)}
    for ci in range(n + 1):
        # 收集当前字符位置上的所有拼音位置
        ps = {p for c, p in states if c == ci}
        if not ps:
            continue
        for L in range(1, min(10, n - ci) + 1):
            w = gold[ci:ci + L]
            pys = word2pys.get(w)
            if not pys:
                continue
            for p in pys:
                pl = len(p)
                for pi in ps:
                    if pi + pl <= m and py.startswith(p, pi):
                        states.add((ci + L, pi + pl))
    ok = (n, m) in states
    cache[key] = ok
    return ok


def build_cases(eval_set, with_context):
    cases = []  # (kind, id, mode, ctx, input, gold)
    for r in eval_set:
        modes = [("sent", r["id"], m, "", r[m], r["text"]) for m in MODES]
        cases.extend(modes)
        if with_context and r.get("context"):
            ctx = r["context"].replace("\t", " ").replace("\n", " ").replace("\r", " ")
            cases.extend([("sent", r["id"], m, ctx, r[m], r["text"]) for m in MODES])
    return cases


def parse_results(path):
    sent = []
    word = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line:
                continue
            a = line.split("\t")
            if a[0] == "sent":
                # kind id mode ctx gold input n rank nbest_rank ww ww_top ab_top top1
                sent.append({
                    "id": a[1], "mode": a[2], "ctx": int(a[3]), "gold": a[4],
                    "input": a[5], "n": int(a[6]), "rank": int(a[7]),
                    "nbest_rank": int(a[8]), "ww": int(a[9]),
                    "ww_top": int(a[10]), "ab_top": int(a[11]), "top1": a[12],
                })
            elif a[0] == "word":
                word.append({
                    "id": a[1], "gold": a[4], "input": a[5], "n": int(a[6]),
                    "rank": int(a[7]), "top1": a[12],
                })
    return sent, word


def summarize(rows, topks=(1, 5, 16), miss_penalty=17.0, with_keys=False):
    n = len(rows)
    if n == 0:
        return None
    res = {"n": n}
    for k in topks:
        res["top%d" % k] = sum(1 for r in rows if 1 <= r["rank"] <= k) / n
    res["mrr"] = sum(1.0 / r["rank"] for r in rows if r["rank"] > 0) / n
    if with_keys:
        keys = sum((r["rank"] if r["rank"] > 0 else miss_penalty) for r in rows) / n
        res["sel_keys"] = keys
        res["total_keys"] = sum(
            (r["rank"] if r["rank"] > 0 else miss_penalty) + len(r["input"]) for r in rows) / n
    return res


def pct(x):
    return "%.2f%%" % (x * 100.0)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--eval", default=os.path.join(ROOT, "eval", "eval_set.jsonl"))
    ap.add_argument("--words", default=os.path.join(ROOT, "eval", "eval_words.tsv"))
    ap.add_argument("--data", default=os.path.join(ROOT, "data"))
    ap.add_argument("--lexicon", default=os.path.join(ROOT, "data", "lexicon.txt"))
    ap.add_argument("--report", default=os.path.join(ROOT, "docs", "EVAL_BASELINE.md"))
    ap.add_argument("--no-context", action="store_true")
    ap.add_argument("--rebuild", action="store_true")
    args = ap.parse_args()

    eval_set = [json.loads(ln) for ln in open(args.eval, encoding="utf-8") if ln.strip()]
    word_cases = []
    with open(args.words, encoding="utf-8") as f:
        for ln in f:
            if ln.startswith("#") or not ln.strip():
                continue
            py, word, cnt = ln.rstrip("\n").split("\t")[:3]
            word_cases.append(("word", "w%04d" % (len(word_cases) + 1), "exact", "",
                               py, word))
    by_id = {r["id"]: r for r in eval_set}

    exe = ensure_binary(args.rebuild)

    with_context = not args.no_context
    cases = word_cases + build_cases(eval_set, with_context)

    tmpdir = tempfile.mkdtemp(prefix="dapeng_eval_")
    cases_path = os.path.join(tmpdir, "cases.tsv")
    out_path = os.path.join(tmpdir, "results.tsv")
    with open(cases_path, "w", encoding="utf-8") as f:
        for c in cases:
            f.write("\t".join(c) + "\n")

    xdg = os.path.join(tmpdir, "xdg")
    os.makedirs(xdg, exist_ok=True)
    env = dict(os.environ)
    env["XDG_DATA_HOME"] = xdg
    t0 = time.time()
    print("跑引擎评测：%d 条用例（句子 %d × %d 模式%s + 词 %d）..." %
          (len(cases), len(eval_set), len(MODES),
           " × 2(上下文)" if with_context else "", len(word_cases)), flush=True)
    subprocess.run([exe, args.data, cases_path, out_path], env=env, check=True)
    elapsed = time.time() - t0
    print("引擎评测完成：%.1f 秒" % elapsed)

    sent_rows, word_rows = parse_results(out_path)

    # ---------------- 词级指标 ----------------
    w_sum = summarize(word_rows, topks=(1, 9), with_keys=False)
    w_by_len = {}
    for r in word_rows:
        w_by_len.setdefault(len(r["gold"]), []).append(r)
    w_len_sum = {L: summarize(rs, topks=(1, 9)) for L, rs in sorted(w_by_len.items())}

    # ---------------- 句子指标 ----------------
    # 按 (ctx, mode) 分组
    groups = defaultdict(list)
    for r in sent_rows:
        groups[(r["ctx"], r["mode"])].append(r)

    # 分句长桶（按 gold 字数，3-5 / 6-8 / 9-10）
    def bucket_of(gold):
        n = len(gold)
        if n <= 5:
            return "3-5字"
        if n <= 8:
            return "6-8字"
        return "9-10字"

    bucket_groups = defaultdict(list)
    for r in sent_rows:
        bucket_groups[(r["ctx"], r["mode"], bucket_of(r["gold"]))].append(r)

    # ---------------- 误差归因 ----------------
    word2pys = load_lexicon_word_pys(args.lexicon)
    lex_cache = {}

    def classify(r):
        rec = by_id.get(r["id"])
        full_py = rec["full"] if rec else r["input"]
        if not lex_can_spell(r["gold"], full_py, word2pys, lex_cache):
            return "D"
        if r["ww_top"] or r["ab_top"]:
            return "C"
        if r["nbest_rank"] == 1:
            return "C"   # 原始整句排第一，被其它候选源/纠错/整词抢占
        if r["rank"] > 1 or r["nbest_rank"] > 1:
            return "B"
        return "A"

    attr = {}  # (ctx, mode) -> Counter(cat)
    err_examples = defaultdict(list)
    labels = {"A": "A 召回瓶颈", "B": "B 判别瓶颈", "C": "C 短路/被抢占", "D": "D 词表/读音缺失"}
    for (ctx, mode), rows in sorted(groups.items()):
        cnt = {"A": 0, "B": 0, "C": 0, "D": 0}
        for r in rows:
            if r["rank"] == 1:
                continue
            c = classify(r)
            cnt[c] += 1
            if ctx == 0 and len(err_examples[c]) < 5:
                err_examples[c].append(r)
        attr[(ctx, mode)] = cnt

    # ---------------- 生成报告 ----------------
    lines = []
    A = lines.append
    A("# dapengime 评测基线（P0，%s）" % time.strftime("%Y-%m-%d"))
    A("")
    A("评测脚本自动生成，勿手改数字。重跑命令：")
    A("")
    A("```bash")
    A(".venv-corpus/bin/python tools/gen_eval_set.py   # 重新抽样需 pypinyin；固定种子结果一致")
    A("python3 tools/eval_ime.py                        # 重跑引擎评测并重写本文件")
    A("```")
    A("")
    A("## 1. 评测集")
    A("")
    lens = defaultdict(int)
    for r in eval_set:
        lens[len(r["text"])] += 1
    A("- 句子：**%d 句**，来自 LCCC valid 留出集（`~/dev/corpus/holdout/lccc_valid.txt`，" % len(eval_set))
    A("  60.8 万汉字，未参与词典/ngram 统计），纯汉字 3–10 字，固定种子 20261228 抽样。")
    A("- 句长分布：" + "、".join("%d字 %d" % kv for kv in sorted(lens.items())))
    A("- 每句 4 种输入：全拼 `full`、逐音节首字母 `abbrev`、前一半音节全拼+后一半首字母 `mixed`、")
    A("  全拼随机 1 处水平邻键错 `typo`（记录错键位置）。上下文 = 留出语料上一行原文截尾 30 字。")
    A("- 词级用例：**%d 个** 2–4 字词，来自留出语料分词结果的高频词，输入取词典里该词的拼音键，" % len(word_rows))
    A("  gold = 该词，用 `ime_query(EXACT, 9)` 测 top-1 / top-9 候选覆盖。")
    A("- 引擎：真实 `ime_query_unified`（带 8M 神经重排、bigram/trigram、全量词库），")
    A("  打开时 `XDG_DATA_HOME` 指向空临时目录（不读本机 pro 词库/配置），不挂用户词库。")
    A("  带上文时用 `ime_learn(eng, \"\", 上一句, 1.0)` 灌入 `recent_words`，不是评测脚本自己打分。")
    A("")
    A("## 2. 句子级指标")
    A("")
    A("口径：`top-k` = 最终 unified 候选列表里 gold 出现在前 k 位；`MRR` 为 gold 名次倒数均值；")
    A("`平均选词键` = gold 在第 r 位记 r 次按键（第 1 位 1 次，第 r 位下移 r-1 再确认），")
    A("未进前 16 记 17；`含拼音总按键` = 平均选词键 + 输入字母数。")
    A("`nbest召回` = 原始整句 n-best（未合并、未神经重排）里 gold 出现率；分母为该模式用例数。")
    A("")
    for ctx in ([0, 1] if with_context else [0]):
        A("### %s" % ("带上文（上一句）" if ctx else "不带上下文"))
        A("")
        A("| 模式 | 用例 | top-1 | top-5 | top-16 | MRR | 平均选词键 | 含拼音总按键 | nbest召回 |")
        A("|---|---:|---:|---:|---:|---:|---:|---:|---:|")
        for mode in MODES:
            rows = groups.get((ctx, mode), [])
            if not rows:
                continue
            s = summarize(rows, with_keys=True)
            nb_hit = sum(1 for r in rows if r["nbest_rank"] > 0) / len(rows)
            A("| %s | %d | %s | %s | %s | %.3f | %.2f | %.2f | %s |" % (
                MODE_LABELS[mode], s["n"], pct(s["top1"]), pct(s["top5"]), pct(s["top16"]),
                s["mrr"], s["sel_keys"], s["total_keys"], pct(nb_hit)))
        A("")
    if with_context:
        A("### 上下文消融（带上文 − 不带上下文，top-1 百分点）")
        A("")
        A("| 模式 | 无上下文 top-1 | 有上下文 top-1 | 变化 |")
        A("|---|---:|---:|---:|")
        for mode in MODES:
            a = summarize(groups.get((0, mode), []))
            b = summarize(groups.get((1, mode), []))
            if a and b:
                A("| %s | %s | %s | %+.2fpp |" % (
                    MODE_LABELS[mode], pct(a["top1"]), pct(b["top1"]),
                    (b["top1"] - a["top1"]) * 100))
        A("")
    A("### 分句长（≈输入长度，gold 字数；带上下文 top-1）")
    A("")
    A("| 模式 | 3-5 字 | 6-8 字 | 9-10 字 |")
    A("|---|---:|---:|---:|")
    for mode in MODES:
        vals = []
        for b in ("3-5字", "6-8字", "9-10字"):
            s = summarize(bucket_groups.get((1, mode, b), []))
            vals.append(pct(s["top1"]) if s else "-")
        A("| %s | %s | %s | %s |" % (MODE_LABELS[mode], vals[0], vals[1], vals[2]))
    A("")
    A("## 3. 词级指标（精确查询 top-9）")
    A("")
    if w_sum:
        A("| 词长 | 用例 | top-1 | top-9 | MRR@9 |")
        A("|---|---:|---:|---:|---:|")
        A("| 全部 | %d | %s | %s | %.3f |" % (
            w_sum["n"], pct(w_sum["top1"]), pct(w_sum["top9"]), w_sum["mrr"]))
        for L, s in w_len_sum.items():
            A("| %d 字 | %d | %s | %s | %.3f |" % (
                L, s["n"], pct(s["top1"]), pct(s["top9"]), s["mrr"]))
        A("")
    A("## 4. 误差归因（top-1 错误用例）")
    A("")
    A("归因口径（按优先级判定）：")
    A("")
    A("- **D 词表/读音缺失**：用 gold 的正确全拼在 `data/lexicon.txt` 上做词级 DP 拼不出 gold 原文")
    A("  （说明词典缺词或读音不匹配，不是排序问题）。")
    A("- **C 短路/被抢占**：`whole_word` 整词吃满输入置顶、简拼整词键吃满输入置顶，或 gold 本来是原始")
    A("  整句 n-best 第 1 名但 unified 第 1 名被其它候选源（纠错/词组/混拼）顶掉。")
    A("- **B 判别瓶颈**：gold 出现在 unified top-16 或原始 n-best 里，但排在 2 名及以后。")
    A("- **A 召回瓶颈**：gold 不在 unified top-16，也不在原始整句 n-best 里（解码器没解出来）。")
    A("")
    A("| 上下文 | 模式 | top-1 错误数 | A 召回 | B 判别 | C 短路 | D 词表 |")
    A("|---|---|---:|---:|---:|---:|---:|")
    for ctx in ([0, 1] if with_context else [0]):
        for mode in MODES:
            rows = groups.get((ctx, mode), [])
            if not rows:
                continue
            errs = sum(1 for r in rows if r["rank"] != 1)
            c = attr.get((ctx, mode), {})
            A("| %s | %s | %d | %d | %d | %d | %d |" % (
                "有" if ctx else "无", MODE_LABELS[mode], errs,
                c.get("A", 0), c.get("B", 0), c.get("C", 0), c.get("D", 0)))
    A("")
    if err_examples:
        A("### 错误样例（不带上下文，每类最多 5 条）")
        A("")
        A("| 类型 | 模式 | 输入 | gold | 引擎 top-1 | gold 名次 | nbest 名次 |")
        A("|---|---|---|---|---|---:|---:|")
        for cat in ("A", "B", "C", "D"):
            for r in err_examples.get(cat, []):
                A("| %s | %s | `%s` | %s | %s | %d | %d |" % (
                    labels[cat], MODE_LABELS[r["mode"]], r["input"], r["gold"],
                    r["top1"] or "-", r["rank"], r["nbest_rank"]))
        A("")
    A("## 5. 已知局限")
    A("")
    A("- gold 出自真实语料，pypinyin 对多音字/专名的默认读法可能错；这类会进 D 类，人工看样例时注意。")
    A("- `typo` 类只改 1 个字母且只改水平邻键，不含漏字/多字；修复能力以后可单列。")
    A("- 上下文只有上一句，且灌入引擎后 `recent_words` 也参与 0.35 最近用词加分和 bigram，")
    A("  这是产品路径的真实行为，但无法把「神经重排受益」和「bigram/recent 加分受益」拆开。")
    A("")
    A("## 6. 基线怎么用")
    A("")
    A("- 之后任何词库/ngram/读音/排序改动，先跑同一套评测集对比 top-1、MRR、归因分布；")
    A("  改一个变量跑一次，指标不升就回退。")
    A("- 分模式看：全拼看整句解码+神经重排，简拼看缩写索引+声母解码，混拼看缩略路径，")
    A("  typo 看纠错/模糊；词级指标单独监控词典本身排序，不受整句链路影响。")
    A("")

    report = "\n".join(lines) + "\n"
    os.makedirs(os.path.dirname(args.report), exist_ok=True)
    with open(args.report, "w", encoding="utf-8") as f:
        f.write(report)
    print("报告已写入: %s" % args.report)

    # 控制台摘要
    print("\n== 句子 top-1 / MRR ==")
    for ctx in ([0, 1] if with_context else [0]):
        for mode in MODES:
            rows = groups.get((ctx, mode), [])
            if rows:
                s = summarize(rows, with_keys=True)
                print("%s %-6s n=%d top1=%s top5=%s MRR=%.3f keys=%.2f" % (
                    "ctx" if ctx else "no ", mode, s["n"], pct(s["top1"]),
                    pct(s["top5"]), s["mrr"], s["total_keys"]))
    if w_sum:
        print("word  n=%d top1=%s top9=%s MRR=%.3f" % (
            w_sum["n"], pct(w_sum["top1"]), pct(w_sum["top9"]), w_sum["mrr"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 HuggingFace 镜像流式抓取 JSONL 语料，只保留正文并截断到指定字数。

用于扩充大鹏输入法 ngram 语料：不把几 GB 的原始文件整份落盘，而是边下载
边解析每行 JSON、抽取正文字段、按 CJK 汉字计数，达到 --max-chars 就停止。
输出一行一段的 UTF-8 纯文本，可直接喂给 build_word_bigram.py / ngram_builder。

支持三种语料（都已核对过格式）：
  --preset novel     wdndev/webnovel-chinese（Apache-2.0，网络小说）
  --preset news      YeungNLP/firefly-pretrain-dataset thucnews.jsonl（新闻）
  --preset webtext   YeungNLP/firefly-pretrain-dataset webText2019zh.jsonl（社区）
  --preset wiki      wtlaser126com/wikipedia-zh-cn（完整维基 JSONL）

也可以直接给 --url + --field 抓任意 JSONL。

用法：
  python3 tools/fetch_corpus.py --preset novel --max-chars 80000000 \
      --out ~/.cache/dapengime/corpus_novel.txt
"""

import argparse
import json
import os
import re
import sys
import time
import urllib.request

HF = "https://hf-mirror.com/datasets/"
PRESETS = {
    "novel": (
        [HF + "wdndev/webnovel-chinese/resolve/main/data/webnovel_0.jsonl"],
        "text",
    ),
    "news": (
        [HF + "YeungNLP/firefly-pretrain-dataset/resolve/main/thucnews.jsonl"],
        "text",
    ),
    "webtext": (
        [HF + "YeungNLP/firefly-pretrain-dataset/resolve/main/webText2019zh.jsonl"],
        "text",
    ),
    "wiki": (
        [HF + "wtlaser126com/wikipedia-zh-cn/resolve/main/"
              "wikipedia-zh-cn-20250901.json"],
        "text",
    ),
}

CJK_RE = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]")


def main():
    ap = argparse.ArgumentParser(description="流式抓取 JSONL 语料为纯文本")
    ap.add_argument("--preset", choices=sorted(PRESETS), default=None)
    ap.add_argument("--url", action="append", default=[])
    ap.add_argument("--field", default=None, help="正文字段名，默认用预设")
    ap.add_argument("--max-chars", type=int, default=80000000)
    ap.add_argument("--out", required=True)
    ap.add_argument("--label", default=None)
    args = ap.parse_args()

    urls, field = [], args.field
    if args.preset:
        urls, preset_field = PRESETS[args.preset]
        field = field or preset_field
    urls = args.url + urls
    if not urls or not field:
        sys.stderr.write("需要 --preset 或 --url + --field\n")
        return 1
    label = args.label or args.preset or "corpus"

    total = 0
    docs = 0
    read_bytes = 0
    t0 = time.time()
    last_log = t0
    with open(args.out, "w", encoding="utf-8") as out:
        for url in urls:
            # --url 也可以给本地文件路径（已下载的原始 jsonl/json），省得重新走网络
            if not url.startswith("http") and os.path.exists(url):
                r = open(url, "rb")
            else:
                req = urllib.request.Request(url, headers={"User-Agent": "dapeng-corpus/1.0"})
                r = urllib.request.urlopen(req, timeout=120)
            with r:
                # 按行增量解码：JSONL 每行一条；网络分块不按行切也没关系
                buf = b""
                while True:
                    chunk = r.read(1 << 20)
                    if not chunk:
                        break
                    read_bytes += len(chunk)
                    buf += chunk
                    while True:
                        nl = buf.find(b"\n")
                        if nl < 0:
                            break
                        raw, buf = buf[:nl], buf[nl + 1:]
                        line = raw.decode("utf-8", "ignore").strip()
                        if not line:
                            continue
                        try:
                            d = json.loads(line)
                        except Exception:
                            continue
                        if not isinstance(d, dict):
                            continue
                        text = d.get(field)
                        if not isinstance(text, str) or not text:
                            continue
                        # 一条文档压成一行，内部换行变空格；build 侧按 CJK 连续段再切
                        text = " ".join(text.split())
                        n = len(CJK_RE.findall(text))
                        if n == 0:
                            continue
                        out.write(text + "\n")
                        docs += 1
                        total += n
                        if total >= args.max_chars:
                            break
                    now = time.time()
                    if now - last_log >= 15:
                        sys.stdout.write(
                            "[%s] %.0f MB, %d 篇, %.2f 亿字, %.1f MB/s\n"
                            % (label, read_bytes / 1048576, docs, total / 1e8,
                               read_bytes / 1048576 / max(now - t0, 0.1)))
                        sys.stdout.flush()
                        last_log = now
                    if total >= args.max_chars:
                        break
            if total >= args.max_chars:
                break
    dt = time.time() - t0
    sys.stdout.write(
        "[%s] 完成：%d 篇, %d 汉字 (%.2f 亿), 下载 %.0f MB, 用时 %.1f 分钟 -> %s\n"
        % (label, docs, total, total / 1e8, read_bytes / 1048576, dt / 60, args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())

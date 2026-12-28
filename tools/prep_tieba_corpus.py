#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把百度贴吧语料（KrisTHL181/tieba-sunxiaochuan-ruozhi，ODC-BY）转成纯文本。

原始数据：shards/{threads,posts,comments}/part-*.jsonl.zst
输出一行一条：主题帖取 title + 首楼正文，楼层与楼中楼取 text；
去掉控制字符、`回复@某人 :` 前缀与空白，按正文精确去重（贴吧复读机多，
避免 n-gram 被同一句话刷高）。

用法：
  .venv-corpus/bin/python tools/prep_tieba_corpus.py \
      --raw /home/peng/dev/corpus/raw/tieba --out /home/peng/dev/corpus/text/corpus_tieba.txt
"""
import argparse
import hashlib
import io
import json
import os
import re
import sys

import zstandard

CJK_RE = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]")
CTRL_RE = re.compile(r"[\x00-\x1f\x7f\u200b-\u200f\ufeff]")
REPLY_RE = re.compile(r"^回复\s*@[^:：\s]{1,40}\s*[:：]\s*")
WS_RE = re.compile(r"\s+")
URL_RE = re.compile(r"https?://\S+")


def clean(s):
    s = CTRL_RE.sub(" ", str(s or ""))
    s = URL_RE.sub(" ", s)
    s = WS_RE.sub(" ", s).strip()
    s = REPLY_RE.sub("", s).strip()
    return s


def iter_file(path):
    with open(path, "rb") as fh:
        reader = zstandard.ZstdDecompressor().stream_reader(fh)
        buf = b""
        for chunk in iter(lambda: reader.read(1 << 20), b""):
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                if not line.strip():
                    continue
                try:
                    rec = json.loads(line)
                except Exception:
                    continue
                if isinstance(rec, dict):
                    yield rec
        if buf.strip():
            try:
                rec = json.loads(buf)
                if isinstance(rec, dict):
                    yield rec
            except Exception:
                pass


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--raw", required=True, help="解包后的 tieba 目录（含 threads/posts/comments）")
    ap.add_argument("--out", required=True)
    ap.add_argument("--max-chars", type=int, default=0)
    ap.add_argument("--max-doc", type=int, default=600)
    ap.add_argument("--min-cjk", type=int, default=2)
    args = ap.parse_args()

    seen = set()
    total = lines = dup = 0
    with io.open(args.out, "w", encoding="utf-8") as w:
        for kind in ("threads", "posts", "comments"):
            d = os.path.join(args.raw, kind)
            if not os.path.isdir(d):
                continue
            n0, c0 = lines, total
            for name in sorted(os.listdir(d)):
                if not name.endswith(".jsonl.zst"):
                    continue
                for rec in iter_file(os.path.join(d, name)):
                    if kind == "threads":
                        raw = " ".join(x for x in (clean(rec.get("title")), clean(rec.get("text"))) if x)
                    else:
                        raw = clean(rec.get("text"))
                    if not raw:
                        continue
                    if len(raw) > args.max_doc:
                        raw = raw[:args.max_doc].rstrip()
                    if len(CJK_RE.findall(raw)) < args.min_cjk:
                        continue
                    h = int.from_bytes(hashlib.blake2b(raw.encode("utf-8"), digest_size=8).digest(), "big")
                    if h in seen:
                        dup += 1
                        continue
                    seen.add(h)
                    w.write(raw + "\n")
                    lines += 1
                    total += len(CJK_RE.findall(raw))
                    if args.max_chars and total >= args.max_chars:
                        break
                if args.max_chars and total >= args.max_chars:
                    break
            sys.stdout.write("%s: %d 行 / %d 汉字\n" % (kind, lines - n0, total - c0))
            if args.max_chars and total >= args.max_chars:
                break
    sys.stdout.write("合计 %d 行 / %d 汉字，去重 %d 条 → %s\n" % (lines, total, dup, args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())

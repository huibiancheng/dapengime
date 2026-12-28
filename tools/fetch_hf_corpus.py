#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 hf-mirror 拉取新版中文语料，边下边抽正文，输出「一行一段」纯文本。

与 fetch_corpus.py（JSONL 单文件）和 prep_corpus_text.py（本地口语转写）互补：
这里处理 2024-2026 的 HuggingFace 语料，格式多为 parquet / jsonl.zst / tar.gz，
单个文件几百 MB 到几 GB。parquet 用 fsspec 的 HTTP range 读，只拉需要的列和
row group，不落地整份原文件；jsonl.zst 用 zstd 流式解压；tar.gz（萌娘百科
wikitext 归档）用 tarfile 流式解包，到字数上限就断流。

依赖（建一个独立 venv，不要装进系统 python）：
  python3 -m venv .venv-corpus
  .venv-corpus/bin/pip install -i https://pypi.tuna.tsinghua.edu.cn/simple \
      pyarrow fsspec aiohttp zstandard
繁体转简体用系统 /usr/bin/opencc（t2s），只对 fineweb2 和 moegirl 开。

用法：
  .venv-corpus/bin/python tools/fetch_hf_corpus.py --preset zhihu --max-chars 120000000 \
      --out /home/peng/dev/corpus/text/corpus_zhihu2026.txt
  .venv-corpus/bin/python tools/fetch_hf_corpus.py --preset fineweb2 --shards 0,1 \
      --max-chars 300000000 --out .../corpus_fineweb2.txt
  .venv-corpus/bin/python tools/fetch_hf_corpus.py --preset moegirl \
      --max-chars 100000000 --out .../corpus_moegirl.txt
"""
import argparse
import io
import json
import re
import subprocess
import sys
import tarfile
import time
import urllib.request

import zstandard

HF = "https://hf-mirror.com/datasets/"
UA = {"User-Agent": "dapeng-corpus/1.0"}
CJK_RE = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]")
WS_RE = re.compile(r"\s+")

# 每个 preset：kind / files（{i} 可被 --shards 展开）/ fields / 清洗方式
#   max_doc   单段截断长度，防一篇长答案把统计带偏
#   min_cjk   至少含几个汉字才收
#   t2s       是否经 opencc 转简体
#   clean     markdown / wikitext / none
PRESETS = {
    # 知乎问答 9,229,394 条回答，2010-12~2026-10，40.7 GB 正文，ODC-BY
    "zhihu": {
        "kind": "jsonl.zst",
        "file_fmt": "KrisTHL181/zhihu-qa/resolve/main/shards/part-{i:06d}.jsonl.zst",
        "shards": [1],
        "fields": ("question_title", "content"),
        "joiner": "\n",
        "clean": "markdown",
        "max_doc": 4000, "min_cjk": 8, "t2s": False,
    },
    # FineWeb-2 cmn_Hani（2024 CommonCrawl，ODC-BY，1.62 TB / 每分片约 28 亿字）
    # 分片名不是连续 0..370：是 000_00000 这种三段序号，--shards 传文件序号
    "fineweb2": {
        "kind": "parquet",
        "file_fmt": "HuggingFaceFW/fineweb-2/resolve/main/data/cmn_Hani/train/000_{i:05d}.parquet",
        "shards": [0],
        "fields": ("text",),
        "joiner": "\n",
        "clean": "markdown",
        "max_doc": 8000, "min_cjk": 8, "t2s": True,
    },
    # 中文 FineWeb-Edu 质量过滤版（opencsg，Apache-2.0，教育/知识为主）
    "edu_map": {
        "kind": "parquet",
        "file_fmt": "opencsg/chinese-fineweb-edu/resolve/main/map/{i:05d}.parquet",
        "shards": [0],
        "fields": ("text",),
        "joiner": "\n",
        "clean": "none",
        "max_doc": 8000, "min_cjk": 8, "t2s": False,
    },
    "edu_cci2": {
        "kind": "parquet",
        "file_fmt": "opencsg/chinese-fineweb-edu/resolve/main/cci2/{i:05d}.parquet",
        "shards": [0],
        "fields": ("text",),
        "joiner": "\n",
        "clean": "none",
        "max_doc": 8000, "min_cjk": 8, "t2s": False,
    },
    "edu_tele": {
        "kind": "parquet",
        "file_fmt": "opencsg/chinese-fineweb-edu/resolve/main/tele/{i:05d}.parquet",
        "shards": [0],
        "fields": ("text",),
        "joiner": "\n",
        "clean": "none",
        "max_doc": 8000, "min_cjk": 8, "t2s": False,
    },
    # COIG-CQIA 全量 149 MB：知乎/小红书/豆瓣/考试/金融/百科/segmentfault 等人工语料
    "coig_cqia": {
        "kind": "jsonl",
        "files": ["m-a-p/COIG-CQIA/resolve/main/COIG-CQIA-full.jsonl"],
        "fields": ("instruction", "input", "output"),
        "joiner": "\n",
        "clean": "none",
        "max_doc": 6000, "min_cjk": 6, "t2s": False,
    },
    # 医疗问诊：Mxode/Chinese-Medical-Instruct-1M（CC-BY-SA-4.0，jsonl）
    "medical": {
        "kind": "jsonl",
        "files": ["Mxode/Chinese-Medical-Instruct-1M/resolve/main/medical-train.jsonl"],
        "fields": ("prompt", "response"),
        "joiner": "\n",
        "clean": "markdown",
        "max_doc": 3000, "min_cjk": 6, "t2s": False,
    },
    # TapTap 手游玩家评论 4 万条（cc-by-4.0，parquet 4.7 MB）
    "taptap": {
        "kind": "parquet",
        "files": ["everyinfra/taptap-chinese-mobile-game-reviews/resolve/main/data/taptap_game_reviews.parquet"],
        "fields": ("game_name", "review_content"),
        "joiner": " ",
        "clean": "none",
        "max_doc": 500, "min_cjk": 4, "t2s": False,
    },
    # 萌娘百科 wikitext 归档（CC-BY-NC-SA 3.0，2026-12 版 782 MB）——二次元/游戏词
    "moegirl": {
        "kind": "targz_wikitext",
        "files": ["milashkaarshif/MoeGirlPedia_wikitext_raw_archive/resolve/main/mgp_archive_2612.tar.gz"],
        "clean": "wikitext",
        "max_doc": 6000, "min_cjk": 10, "t2s": True,
    },
}


# ---------------------------------------------------------------- 清洗

def clean_markdown(s):
    s = re.sub(r"!\[[^\]]*\]\([^)]*\)", " ", s)
    s = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", s)
    s = re.sub(r"https?://\S+", " ", s)
    s = re.sub(r"```.*?```", " ", s, flags=re.S)
    s = re.sub(r"<[^>]+>", " ", s)
    s = re.sub(r"[#*`>~|]+", " ", s)
    return s


def clean_wikitext(s):
    s = re.sub(r"<!--.*?-->", " ", s, flags=re.S)
    s = re.sub(r"<ref[^>]*/>", " ", s)
    s = re.sub(r"<ref.*?</ref>", " ", s, flags=re.S)
    s = re.sub(r"<[^>]+>", " ", s)
    for _ in range(4):
        s = re.sub(r"\{\{[^{}]*\}\}", " ", s)
    s = re.sub(r"\[\[(?:File|文件|Image|图像|Category|分类|Special|特殊)[:\uff1a][^\]]*\]\]", " ", s, flags=re.I)
    s = re.sub(r"\[\[[^\]|]*\|([^\]]*)\]\]", r"\1", s)
    s = re.sub(r"\[\[([^\]]*)\]\]", r"\1", s)
    s = re.sub(r"\[(?:https?:)?//\S+\s+([^\]]*)\]", r"\1", s)
    s = re.sub(r"\[(?:https?:)?//\S+\]", " ", s)
    lines = [l for l in s.split("\n") if not l.strip().startswith(("|", "{|", "|}", "!"))]
    s = "\n".join(lines)
    s = re.sub(r"'{2,}", "", s)
    s = re.sub(r"^=+\s*(.*?)\s*=+\s*$", r"\1", s, flags=re.M)
    s = re.sub(r"__(?:NOTOC|TOC|FORCETOC|NOEDITSECTION)__", " ", s)
    return s


CLEANERS = {"markdown": clean_markdown, "wikitext": clean_wikitext, "none": lambda s: s}


def normalize(text, max_doc, min_cjk, clean, t2s_buf=None):
    """单段清洗 + 空白折叠 + 截断。处理前先积累 t2s_buf 的繁体转换见 Runner。"""
    text = CLEANERS[clean](text)
    text = WS_RE.sub(" ", text).strip()
    if len(text) > max_doc:
        text = text[:max_doc].rstrip()
    if not text:
        return None
    if len(CJK_RE.findall(text)) < min_cjk:
        return None
    return text


# ---------------------------------------------------------------- 输出（带批量 t2s）

class Writer:
    def __init__(self, path, t2s):
        self.f = open(path, "w", encoding="utf-8")
        self.t2s = t2s
        self.buf = []
        self.docs = 0
        self.chars = 0
        self.cjk = 0

    def add(self, text):
        self.buf.append(text)
        self.docs += 1
        self.chars += len(text)
        self.cjk += len(CJK_RE.findall(text))
        if len(self.buf) >= 500:
            self.flush()

    def flush(self):
        if not self.buf:
            return
        block = "\n".join(self.buf) + "\n"
        if self.t2s:
            r = subprocess.run(["opencc", "-c", "t2s"], input=block,
                               capture_output=True, text=True, check=True)
            block = r.stdout
        self.f.write(block)
        self.buf = []

    def close(self):
        self.flush()
        self.f.close()


def url_of(rel):
    return rel if rel.startswith("http") else HF + rel


# ---------------------------------------------------------------- 各格式读取

def iter_parquet(url, fields):
    import fsspec
    import pyarrow.parquet as pq
    fs = fsspec.filesystem("http")
    with fs.open(url, "rb", block_size=16 * 1024 * 1024) as f:
        pf = pq.ParquetFile(f)
        cols = [c for c in fields if c in pf.schema_arrow.names]
        if not cols:
            raise SystemExit("parquet 列不存在: %s 可选=%s" % (fields, pf.schema_arrow.names))
        for rg in range(pf.metadata.num_row_groups):
            tb = pf.read_row_group(rg, columns=cols)
            lists = [tb.column(c).to_pylist() for c in cols]
            n = tb.num_rows
            del tb
            for k in range(n):
                yield {c: (lists[j][k] or "") for j, c in enumerate(cols)}


def stream_jsonl(url, fields, zst):
    req = urllib.request.Request(url, headers=UA)
    r = urllib.request.urlopen(req, timeout=120)
    if zst:
        reader = zstandard.ZstdDecompressor().stream_reader(r)
        buf = b""
        for chunk in iter(lambda: reader.read(1 << 20), b""):
            buf += chunk
            while True:
                nl = buf.find(b"\n")
                if nl < 0:
                    break
                line, buf = buf[:nl], buf[nl + 1:]
                rec = _loads(line)
                if rec is not None:
                    yield rec
        if buf.strip():
            rec = _loads(buf)
            if rec is not None:
                yield rec
    else:
        for raw in r:
            rec = _loads(raw)
            if rec is not None:
                yield rec
    r.close()


def _loads(raw):
    raw = raw.strip()
    if not raw:
        return None
    try:
        d = json.loads(raw)
        return d if isinstance(d, dict) else None
    except Exception:
        return None


def stream_targz_wikitext(url):
    req = urllib.request.Request(url, headers=UA)
    r = urllib.request.urlopen(req, timeout=120)
    try:
        tf = tarfile.open(fileobj=r, mode="r|gz")
        for m in tf:
            if not m.isfile() or not m.name.lower().endswith(".txt"):
                continue
            f = tf.extractfile(m)
            if f is None:
                continue
            data = f.read()
            yield {"title": m.name.rsplit("/", 1)[-1], "text": data.decode("utf-8", "ignore")}
    finally:
        r.close()


# ---------------------------------------------------------------- 主循环

def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--preset", choices=sorted(PRESETS))
    ap.add_argument("--shards", default=None, help="覆盖 preset 的 shards，逗号分隔，如 0,1,2")
    ap.add_argument("--url", action="append", default=[], help="额外/自定义文件（可多个，hf 相对路径或完整 URL）")
    ap.add_argument("--kind", choices=["parquet", "jsonl", "jsonl.zst", "targz_wikitext"])
    ap.add_argument("--fields", default=None, help="正文字段，逗号分隔（自定义 URL 时必填）")
    ap.add_argument("--clean", choices=sorted(CLEANERS))
    ap.add_argument("--max-chars", type=int, default=100_000_000, help="正文总字数上限")
    ap.add_argument("--max-doc", type=int, default=None)
    ap.add_argument("--min-cjk", type=int, default=None)
    ap.add_argument("--t2s", action="store_true", default=None, help="强制繁转简")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    if args.preset:
        p = PRESETS[args.preset]
        kind = p["kind"]
        files = list(p.get("files", []))
        if "file_fmt" in p:
            shards = ([int(x) for x in args.shards.split(",")] if args.shards else p["shards"])
            files += [p["file_fmt"].format(i=s) for s in shards]
        fields = p.get("fields", ())
        clean = args.clean or p["clean"]
        max_doc = args.max_doc if args.max_doc is not None else p["max_doc"]
        min_cjk = args.min_cjk if args.min_cjk is not None else p["min_cjk"]
        t2s = p["t2s"] if args.t2s is None else args.t2s
        joiner = p.get("joiner", "\n")
    else:
        assert args.url and args.kind and args.fields, "--url/--kind/--fields 必填"
        kind, files, clean = args.kind, args.url, args.clean or "none"
        fields = tuple(args.fields.split(","))
        max_doc = args.max_doc or 8000
        min_cjk = args.min_cjk or 6
        t2s = bool(args.t2s)
        joiner = "\n"

    w = Writer(args.out, t2s)
    t0 = time.time()
    last = t0
    done = False
    print("[%s] kind=%s files=%d max_chars=%d t2s=%s clean=%s -> %s"
          % (args.preset or "custom", kind, len(files), args.max_chars, t2s, clean, args.out),
          flush=True)
    for rel in files:
        if done:
            break
        url = url_of(rel)
        print("  拉取 %s" % url, flush=True)
        if kind == "parquet":
            recs = iter_parquet(url, fields)
        elif kind == "jsonl":
            recs = stream_jsonl(url, fields, zst=False)
        elif kind == "jsonl.zst":
            recs = stream_jsonl(url, fields, zst=True)
        else:
            recs = stream_targz_wikitext(url)
        for rec in recs:
            if kind == "targz_wikitext":
                raw = rec.get("text", "")
                if rec.get("title"):
                    raw = rec["title"].rsplit(".", 1)[0] + "\n" + raw
            else:
                parts = [str(rec.get(c) or "").strip() for c in fields]
                raw = joiner.join(x for x in parts if x)
            if not raw:
                continue
            text = normalize(raw, max_doc, min_cjk, clean)
            if text is None:
                continue
            w.add(text)
            if w.chars >= args.max_chars:
                done = True
                break
            now = time.time()
            if now - last >= 10:
                dt = now - t0
                print("  [%5.0fs] %d 段 %.2f 亿字 (%.0f 万字/s, %.0f 段/s) cjk=%.2f亿"
                      % (dt, w.docs, w.chars / 1e8, w.chars / 1e4 / max(dt, 0.1),
                         w.docs / max(dt, 0.1), w.cjk / 1e8), flush=True)
                last = now
        print("  -- 文件结束，累计 %d 段 %.3f 亿字" % (w.docs, w.chars / 1e8), flush=True)
    w.close()
    dt = time.time() - t0
    print("完成：%d 段, %.2f 亿字 (%.2f 亿汉字), 用时 %.1f 分钟 -> %s"
          % (w.docs, w.chars / 1e8, w.cjk / 1e8, dt / 60, args.out), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

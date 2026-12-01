#!/usr/bin/env python3
"""生成表情索引 data/emoji.bin

数据来源：python3-emoji（内置 CLDR 中文名与英文名）
    sudo apt install python3-emoji
    或 pip install emoji

拼音来自 data/kMandarin_8105.txt；多音字取常用读音，够关键词检索用。

用法：
    python3 tools/build_emoji.py
    python3 tools/build_emoji.py --out data/emoji.bin
"""
import argparse
import json
import os
import struct
import sys
import unicodedata

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TONE_MAP = {
    "ā": "a", "á": "a", "ǎ": "a", "à": "a",
    "ē": "e", "é": "e", "ě": "e", "è": "e",
    "ī": "i", "í": "i", "ǐ": "i", "ì": "i",
    "ō": "o", "ó": "o", "ǒ": "o", "ò": "o",
    "ū": "u", "ú": "u", "ǔ": "u", "ù": "u",
    "ǖ": "v", "ǘ": "v", "ǚ": "v", "ǜ": "v", "ü": "v",
    "ń": "n", "ň": "n", "ǹ": "n", "ḿ": "m",
}


def load_pinyin():
    table = {}
    path = os.path.join(ROOT, "data", "kMandarin_8105.txt")
    with open(path, encoding="utf-8") as fh:
        for line in fh:
            line = line.strip()
            if not line.startswith("U+"):
                continue
            try:
                code, rest = line[2:].split(":", 1)
                ch = chr(int(code, 16))
                py = rest.strip().split()[0]
            except (ValueError, IndexError):
                continue
            table[ch] = "".join(TONE_MAP.get(c, c) for c in py)
    return table


def is_han(ch):
    return "\u4e00" <= ch <= "\u9fff"


def zh_to_pinyin(name, table):
    full, initials = [], []
    for ch in name:
        if not is_han(ch):
            continue
        py = table.get(ch)
        if not py:
            continue
        full.append(py)
        initials.append(py[0])
    return "".join(full), "".join(initials)


def norm_en(raw):
    s = raw.strip().strip(":")
    return s.replace("_", "").lower()


def en_tokens(raw):
    s = raw.strip().strip(":")
    return [w for w in s.split("_") if len(w) >= 3]


def load_emoji_pkg():
    try:
        import emoji  # noqa: F401
        return emoji
    except ImportError:
        sys.exit("找不到 python3-emoji：sudo apt install python3-emoji 或 pip install emoji")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "data", "emoji.bin"))
    args = ap.parse_args()

    emoji = load_emoji_pkg()
    zh_path = os.path.join(os.path.dirname(emoji.__file__), "unicode_codes", "emoji_zh.json")
    zh = json.load(open(zh_path, encoding="utf-8"))
    table = load_pinyin()

    entries = []
    for idx, (ch, meta) in enumerate(emoji.EMOJI_DATA.items()):
        if meta.get("status") != 2:
            continue
        text = ch.encode("utf-8")
        if len(text) > 60:
            continue
        kws = {}

        name = (zh.get(ch) or "").strip().strip(":")
        if name:
            full, initials = zh_to_pinyin(name, table)
            if full:
                kws[full] = 0
            if initials:
                kws[initials] = 1
            kws[name] = 3

        en = meta.get("en")
        if en:
            kws.setdefault(norm_en(en), 2)
            for tok in en_tokens(en):
                kws.setdefault(tok, 2)
        for alias in meta.get("alias") or []:
            kws.setdefault(norm_en(alias), 2)

        if not kws:
            continue
        weight = max(1, 1000 - idx * 1000 // max(1, len(emoji.EMOJI_DATA)))
        entries.append((text, weight, kws))

    with open(args.out, "wb") as fh:
        fh.write(b"DPEMOJI1")
        fh.write(struct.pack("<I", len(entries)))
        total_kw = 0
        for text, weight, kws in entries:
            fh.write(struct.pack("<H", len(text)))
            fh.write(text)
            fh.write(struct.pack("<H", weight))
            fh.write(struct.pack("<H", len(kws)))
            for kw, typ in kws.items():
                raw = kw.encode("utf-8")
                fh.write(struct.pack("<BH", typ, len(raw)))
                fh.write(raw)
                total_kw += 1

    print(f"[emoji] {len(entries)} 个表情，{total_kw} 个关键词 -> {args.out} "
          f"({os.path.getsize(args.out)} 字节)")


if __name__ == "__main__":
    main()

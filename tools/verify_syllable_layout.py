#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""核对 Android 声韵双拼键位表 SyllableLayout.java 与词典 data/keys.bin 是否一致。

规则：一个拼音音节合法 <=> keys.bin 里存在该键、且它的候选里有至少一个
单字（汉字）候选。按最长的声母前缀切出「声母 + 韵母」，得到每个声母
真正能拼的韵母与零声母成字韵母；和 Java 里写死的表逐项比对，防止词典
更新后键位表过期或误收跨音节伪组合（如 bua = 不嗄）。

用法: python3 tools/verify_syllable_layout.py
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import verify_format_v2 as vf  # noqa: E402

JAVA = os.path.join(ROOT, "platforms/android/app/src/main/java/com/dapeng/ime/SyllableLayout.java")

FINALS = [
    "a", "o", "e", "i", "u", "v", "ai", "ei", "ui", "ao", "ou", "iu",
    "ie", "ve", "er", "an", "en", "in", "un", "vn", "ang", "eng", "ing",
    "ong", "ia", "iao", "ian", "iang", "iong", "ua", "uo", "uai", "uan",
    "uang", "ue",
]
INITIALS = [
    "q", "w", "zh", "r", "t", "ch", "sh", "y",
    "s", "d", "f", "g", "h", "j", "k", "l",
    "z", "x", "c", "b", "n", "m", "p",
]


def parse_java():
    text = open(JAVA, encoding="utf-8").read()
    rows = {}
    for name in ("ROW1", "ROW2", "ROW3", "ZERO_FINALS", "INITIALS"):
        m = re.search(name + r"\s*=\s*\{(.*?)\};", text, re.S)
        if not m:
            raise SystemExit(f"找不到 {name} 数组")
        rows[name] = re.findall(r'"([a-z]*)"', m.group(1))
    # ROW3 里的空键写成 ""，正则 [a-z]* 能匹配到空串；但 INITIALS 不含空键
    table = {}
    for ini, finals in re.findall(r'put\(m,\s*"([a-z]+)",\s*"([a-z ]*)"\);', text):
        table[ini] = finals.split()
    return rows, table


def main():
    rows, table = parse_java()
    ki = vf.KeyIndex(os.path.join(ROOT, "data/keys.bin"))
    cr = vf.CandReader(os.path.join(ROOT, "data/candidates.bin"))

    def is_syllable(py):
        off = ki.get(py.encode())
        if not off:
            return False
        return any(len(w) == 1 and "\u4e00" <= w <= "\u9fff" for w, _ in cr.get(off))

    expected = {ini: [] for ini in INITIALS}
    zero = []
    for f in FINALS:
        if is_syllable(f):
            zero.append(f)
    for ini in INITIALS:
        for f in FINALS:
            if is_syllable(ini + f):
                expected[ini].append(f)

    errors = []
    if rows["INITIALS"] != INITIALS:
        errors.append(f"INITIALS 顺序不一致: {rows['INITIALS']}")
    for name, expect_len in (("ROW1", 8), ("ROW2", 8), ("ROW3", 8)):
        if len(rows[name]) != expect_len:
            errors.append(f"{name} 不是 {expect_len} 键: {len(rows[name])}")
    row_initials = [k for r in ("ROW1", "ROW2", "ROW3") for k in rows[r] if k and k in table]
    row_empty = [k for r in ("ROW1", "ROW2", "ROW3") for k in rows[r] if not k]
    if sorted(row_initials) != sorted(INITIALS):
        errors.append(f"第一页声母与表不一致: {row_initials}")
    if len(row_empty) != 1:
        errors.append(f"第一页空键应恰 1 个，实际 {len(row_empty)}")
    if sorted(zero) != sorted(rows["ZERO_FINALS"]):
        errors.append(f"零声母韵母期望 {zero}，Java 写的是 {sorted(rows['ZERO_FINALS'])}")
    for ini in INITIALS:
        if table.get(ini, []) != expected[ini]:
            errors.append(f"声母 {ini}: 期望 {' '.join(expected[ini])}\n          Java {' '.join(table.get(ini, []))}")
    if set(table) != set(INITIALS):
        errors.append(f"声母表多/少: {sorted(set(table) ^ set(INITIALS))}")

    total = len(zero) + sum(len(x) for x in expected.values())
    if errors:
        print("声韵双拼键位表与词典不一致：")
        for e in errors:
            print("  -", e)
        return 1
    print(f"[OK] 第一页 {len(row_initials)} 声母 + 1 空键，"
          f"第二页共 {total - len(zero)} 个声母韵母音节 + {len(zero)} 个零声母音节，合计 {total} 音节与 keys.bin 一致")
    return 0


if __name__ == "__main__":
    sys.exit(main())

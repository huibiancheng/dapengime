# -*- coding: utf-8 -*-
"""
从词级拼音反推「单字 → 全部读音」表（多音字支持的数据基础）

背景：
    kMandarin_8105.txt 每个字只给一个读音（弹 => dàn），
    所以库里只有 dan 弹，用户打 tan 一个字都出不来。
    而 large_pinyin.txt / phrase_pinyin.txt 有 41 万条词级拼音（带声调），
    把「词的字 × 词的音节」对齐后，就能统计出每个字实际出现过的所有读音：
        弹琴 tán qín -> 弹=tán
        子弹 zǐ dàn  -> 弹=dàn
    读音按出现次数排序，次数越多越常用。

用法:
    python tools/build_polyphone.py data [--min-count 2] [--out data/polyphone.txt]
输出格式（UTF-8，制表符分隔，按字排序）:
    字<TAB>读音<TAB>出现次数<TAB>读音<TAB>出现次数...
"""

import os
import sys
from collections import defaultdict

TONE_MAP = str.maketrans(
    'āáǎàēéěèīíǐìōóǒòūúǔùǖǘǚǜüńňǹḿ',
    'aaaaeeeeiiiioooouuuuvvvvvnnnm'
)


def strip_tone(s):
    return s.translate(TONE_MAP).lower()


def is_hanzi(ch):
    return '\u4e00' <= ch <= '\u9fff'


def load_pairs(path):
    """逐行产出 (汉字列表, 音节列表)，只保留长度能对上的"""
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#') or ':' not in line:
                continue
            word, py = line.split(':', 1)
            word = word.strip()
            if not word:
                continue
            syllables = [strip_tone(s) for s in py.strip().split()]
            syllables = [s for s in syllables if s.isalpha()]
            if not syllables:
                continue
            yield word, syllables


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1

    data_dir = sys.argv[1]
    min_count = 2
    out_path = os.path.join(data_dir, 'polyphone.txt')
    args = sys.argv[2:]
    i = 0
    while i < len(args):
        if args[i] == '--min-count' and i + 1 < len(args):
            min_count = int(args[i + 1])
            i += 2
        elif args[i] == '--out' and i + 1 < len(args):
            out_path = args[i + 1]
            i += 2
        else:
            i += 1

    # 汉字的「字-音节」对齐统计: char -> {reading: count}
    seen = defaultdict(lambda: defaultdict(int))
    multi = 0
    aligned = 0
    mismatch = 0

    for name in ('large_pinyin.txt', 'phrase_pinyin.txt'):
        path = os.path.join(data_dir, name)
        if not os.path.exists(path):
            continue
        for word, syllables in load_pairs(path):
            chars = list(word)
            if len(chars) != len(syllables):
                # 儿化、英文数字、多音节字等对不上，直接跳过，
                # 宁可少收几个读音，也不要错位造出假读音
                mismatch += 1
                continue
            if not all(is_hanzi(c) for c in chars):
                continue
            aligned += 1
            for ch, py in zip(chars, syllables):
                seen[ch][py] += 1
            if len(chars) >= 2:
                multi += 1

    # 写表：只要有 ≥2 个读音的字都写出来（单读音的也不需要这张表）
    poly = 0
    with open(out_path, 'w', encoding='utf-8') as f:
        f.write('# 字\t读音\t次数\t...（次数来自词级拼音对齐统计，越多越常用）\n')
        for ch in sorted(seen):
            readings = [(py, n) for py, n in seen[ch].items() if n >= min_count]
            if len(readings) < 2:
                continue
            readings.sort(key=lambda x: -x[1])
            poly += 1
            parts = [ch]
            for py, n in readings:
                parts.append(py)
                parts.append(str(n))
            f.write('\t'.join(parts) + '\n')

    print(f'对齐词条: {aligned}（多字词 {multi}），长度不符跳过: {mismatch}')
    print(f'多音字: {poly} 个（min_count={min_count}）')
    print(f'写出: {out_path}')
    return 0


if __name__ == '__main__':
    sys.exit(main())

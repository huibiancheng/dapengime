# -*- coding: utf-8 -*-
"""给简拼索引追加"长词"（7~20 字），不改动已有词条的权重。

为什么单独做：build_abbrev.py 全量重建会用当前 lexicon/essay 重新打分，
而仓库里的 abbrev.bin 是用更完整的词频数据构建的，全量重建会让"你好"
「中国」这些老词权重整体掉三成，排序回归。所以长词走增量：保留 base
文件里的每个块和权重，只把 7~20 字词按 6~9 个声母的新键插进去。

v3 输出（magic 'ABB3'）：候选只存 (拼音 key 下标 << 8 | 候选序号) + 定点权重，
所以必须同时读 candidates.bin / keys.bin 来做 (词, 拼音) ↔ ref 的双向映射。
默认取与 base 文件同目录的 candidates.bin / keys.bin，也可以用第 5、6 个参数指定。

用法:
  python tools/extend_abbrev.py data/abbrev.bin data/lexicon.txt data/abbrev.bin
  可选第 4 个参数 essay 词频文件（默认同目录 essay.txt），
  第 5、6 个参数 candidates.bin、keys.bin
"""
import math
import os
import sys

import build_abbrev as ba
import dictfmt

MIN_LONG_LEN = 7
MAX_LONG_LEN = 20


def score(word, lex_weight, essay):
    if word in essay:
        return lex_weight * 0.6 + math.log10(essay[word] + 1) * 100.0 * 0.4
    return lex_weight * 0.7


def main():
    if len(sys.argv) < 4:
        print('用法: python tools/extend_abbrev.py <abbrev.bin> <lexicon.txt> <out.bin> '
              '[essay.txt] [candidates.bin] [keys.bin]')
        return 1
    base_path, lex_path, out_path = sys.argv[1:4]
    essay_path = sys.argv[4] if len(sys.argv) > 4 else os.path.join(
        os.path.dirname(os.path.abspath(lex_path)), 'essay.txt')
    data_dir = os.path.dirname(os.path.abspath(base_path))
    cand_path = sys.argv[5] if len(sys.argv) > 5 else os.path.join(data_dir, 'candidates.bin')
    keys_path = sys.argv[6] if len(sys.argv) > 6 else os.path.join(data_dir, 'keys.bin')

    keys, block_words = dictfmt.load_ref_maps(cand_path, keys_path)
    key_index = {py: i for i, py in enumerate(keys)}
    groups = dictfmt.read_abbrev_groups(base_path, keys, block_words)
    before_keys = len(groups)
    before_entries = sum(len(v) for v in groups.values())

    by_len = ba.load_syllables()
    essay = ba.load_essay(essay_path)

    added = 0
    skipped = 0
    for line in open(lex_path, encoding='utf-8'):
        if not line or line.startswith('#'):
            continue
        parts = line.rstrip('\n').split('\t')
        if len(parts) < 3:
            continue
        py, word = parts[0], parts[1]
        if not (MIN_LONG_LEN <= len(word) <= MAX_LONG_LEN):
            continue
        if not all(ba.is_cjk(c) for c in word):
            continue
        syls = ba.split_key(py, by_len, len(word))
        if not syls:
            skipped += 1
            continue
        key = ''.join(s[0] for s in syls)
        try:
            w = float(parts[2])
        except ValueError:
            w = 1.0
        w = score(word, w, essay)
        if py not in key_index:
            print('提示: 词条拼音不在 candidates.bin 中，跳过: %s %s' % (word, py))
            skipped += 1
            continue
        slot = groups.setdefault(key, [])
        # 老块里如果已有同词（理论上不会有，老索引最长 6 字），保留高分
        for i, (ow, owt, _py) in enumerate(slot):
            if ow == word:
                if w > owt:
                    slot[i] = (word, w, py)
                break
        else:
            slot.append((word, w, py))
            added += 1

    dictfmt.write_abbrev_v3(out_path, groups, key_index, block_words)
    size = os.path.getsize(out_path)
    print('基索引: %d 键 / %d 条' % (before_keys, before_entries))
    print('追加长词: %d 条（切分失败 %d）' % (added, skipped))
    print('新索引: %d 键 / %d 条, %.1f MB'
          % (len(groups), sum(len(v) for v in groups.values()), size / 1048576.0))
    for k in ('zhrmghg', 'zgrmjfj', 'rmrb'):
        if k in groups:
            print('  %s: %s' % (k, ' '.join(w for w, _wt, _py in groups[k][:3])))
    return 0


if __name__ == '__main__':
    sys.exit(main())

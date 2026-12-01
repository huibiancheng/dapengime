# -*- coding: utf-8 -*-
"""给简拼索引追加"长词"（7~10 字），不改动已有词条的权重。

为什么单独做：build_abbrev.py 全量重建会用当前 lexicon/essay 重新打分，
而仓库里的 abbrev.bin 是用更完整的词频数据构建的，全量重建会让"你好"
「中国」这些老词权重整体掉三成，排序回归。所以长词走增量：保留 base
文件里的每个块和权重，只把 7~10 字词按 6~9 个声母的新键插进去。

用法:
  python tools/extend_abbrev.py data/abbrev.bin data/lexicon.txt data/abbrev.bin
  可选第 4 个参数指定 essay 词频文件（默认同目录 essay.txt）
"""
import math
import os
import struct
import sys

import build_abbrev as ba

MIN_LONG_LEN = 7
MAX_LONG_LEN = 20


def load_base(path):
    """读回 abbrev.bin：key -> [(word, weight, py)]，保持原有顺序。"""
    d = open(path, 'rb').read()
    magic, n = struct.unpack_from('<II', d, 0)
    if magic != ba.MAGIC:
        raise SystemExit('不是 abbrev.bin: %s' % path)
    offs = struct.unpack_from('<%dI' % n, d, 8)
    groups = {}
    for off in offs:
        pos = off
        klen = struct.unpack_from('<H', d, pos)[0]
        pos += 2
        key = d[pos:pos + klen].decode()
        pos += klen
        cnt = struct.unpack_from('<I', d, pos)[0]
        pos += 4
        arr = []
        for _ in range(cnt):
            wl = struct.unpack_from('<H', d, pos)[0]
            pos += 2
            w = d[pos:pos + wl].decode()
            pos += wl
            wt = struct.unpack_from('<f', d, pos)[0]
            pos += 4
            pl = struct.unpack_from('<H', d, pos)[0]
            pos += 2
            py = d[pos:pos + pl].decode()
            pos += pl
            arr.append((w, wt, py))
        groups[key] = arr
    return groups


def write_index(path, groups):
    blocks = []
    for key in sorted(groups):
        items = sorted(groups[key], key=lambda x: (-x[1], x[0]))[:ba.MAX_PER_KEY]
        kb = key.encode()
        blk = bytearray()
        blk += struct.pack('<H', len(kb)) + kb
        blk += struct.pack('<I', len(items))
        for word, w, py in items:
            wb = word.encode('utf-8')
            pb = py.encode()
            blk += struct.pack('<H', len(wb)) + wb + struct.pack('<f', w)
            blk += struct.pack('<H', len(pb)) + pb
        blocks.append(bytes(blk))

    n = len(blocks)
    header = struct.pack('<II', ba.MAGIC, n)
    cur = 8 + n * 4
    offs = []
    for b in blocks:
        offs.append(cur)
        cur += len(b)
    with open(path, 'wb') as f:
        f.write(header)
        for o in offs:
            f.write(struct.pack('<I', o))
        for b in blocks:
            f.write(b)


def score(word, lex_weight, essay):
    if word in essay:
        return lex_weight * 0.6 + math.log10(essay[word] + 1) * 100.0 * 0.4
    return lex_weight * 0.7


def main():
    if len(sys.argv) < 4:
        print('用法: python tools/extend_abbrev.py <abbrev.bin> <lexicon.txt> <out.bin> [essay.txt]')
        return 1
    base_path, lex_path, out_path = sys.argv[1:4]
    essay_path = sys.argv[4] if len(sys.argv) > 4 else os.path.join(
        os.path.dirname(os.path.abspath(lex_path)), 'essay.txt')

    groups = load_base(base_path)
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

    write_index(out_path, groups)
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

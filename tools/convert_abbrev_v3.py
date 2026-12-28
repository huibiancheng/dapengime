# -*- coding: utf-8 -*-
"""把旧版 abbrev.bin（ABB2/ABB1，逐条存 word/py/f32 weight）转成 v3（ABB3）。

v3 的候选只存 (拼音 key 下标 << 8 | 候选表块内序号) + round(w*32) 的 u16 权重，
词和拼音回查 candidates.bin / keys.bin。转换不改动词条、顺序和权重（只做定点量化），
所以适合迁移已发布的词库——不需要重跑带完整词频的 build_abbrev.

用法:
  python tools/convert_abbrev_v3.py <old_abbrev.bin> <candidates.bin> <keys.bin> <out.bin>
"""
import os
import sys

import dictfmt


def main():
    if len(sys.argv) < 5:
        print('用法: python tools/convert_abbrev_v3.py <old_abbrev.bin> '
              '<candidates.bin> <keys.bin> <out.bin>')
        return 1
    src, cand, keys_path, out = sys.argv[1:5]
    keys, block_words = dictfmt.load_ref_maps(cand, keys_path)
    key_index = {py: i for i, py in enumerate(keys)}
    groups = dictfmt.read_abbrev_groups(src)
    n_entries = sum(len(v) for v in groups.values())
    missing = 0
    for key, arr in groups.items():
        for word, wt, py in arr:
            if py not in key_index:
                missing += 1
    if missing:
        print('错误: %d 条候选的拼音不在 keys.bin 中，无法回指' % missing)
        return 1
    size = dictfmt.write_abbrev_v3(out, groups, key_index, block_words)
    print('简拼键: %d, 候选: %d, 输出: %d 字节 (%.2f MB)'
          % (len(groups), n_entries, size, size / 1048576.0))
    return 0


if __name__ == '__main__':
    sys.exit(main())

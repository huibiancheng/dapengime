# -*- coding: utf-8 -*-
"""
构建首字母单字表 initial.bin —— 声母整句里的"单字边"

整句输入（wsm → 为什么）按声母切段时，两个字母以上可以直接查 abbrev.bin；
但一个字母只能对应一个单字（"w" 可能是 我/为/问…），abbrev.bin 刻意不收
单字（一个字母的简拼键没有意义），所以这里单独做一张小表：

  26 个首字母 -> 该字母下最高频的 64 个单字

权重直接取 lexicon.txt 里的原始值（log10(字频)*100 量级），与 abbrev.bin
同一量纲，解码器统一用 log10(weight+1) 打分。

产物 initial.bin（小端，可 mmap）：
  [u32 magic 'INIT']
  26 个定长块（按 a..z 顺序，每块可为空）:
    [u16 n]
    n x {u16 wlen, word bytes, f32 weight}
  块内按 weight 降序。

为什么单独一个文件而不是重建 abbrev.bin：abbrev.bin 有 15.8 MB，每次改
单字策略都重生成一遍既慢又会让仓库里的二进制反复变动；initial.bin 只有
十几 KB，缺文件时解码器自动跳过单字边（降级为只有多字词）。

用法:
  python tools/build_initial.py data/lexicon.txt data/initial.bin
"""
import os
import struct
import sys
from collections import defaultdict

MAGIC = 0x544E4949        # 'INIT'
MAX_PER_KEY = 64


def is_cjk(ch):
    return '\u4e00' <= ch <= '\u9fff'


def main():
    if len(sys.argv) < 3:
        print('用法: python tools/build_initial.py <lexicon.txt> <initial.bin>')
        return 1
    lex_path, out_path = sys.argv[1], sys.argv[2]

    # letter -> {word: weight}；多音字会落到多个首字母下（重 chong/zhong）
    best = defaultdict(dict)
    total = 0
    for line in open(lex_path, encoding='utf-8'):
        if not line or line.startswith('#'):
            continue
        parts = line.rstrip('\n').split('\t')
        if len(parts) < 3:
            continue
        py, word = parts[0], parts[1]
        if len(word) != 1 or not is_cjk(word):
            continue
        if not py or not all('a' <= c <= 'z' for c in py):
            continue
        letter = py[0]
        try:
            w = float(parts[2])
        except ValueError:
            w = 1.0
        total += 1
        slot = best[letter]
        if w > slot.get(word, -1.0):
            slot[word] = w

    out = bytearray(struct.pack('<I', MAGIC))
    kept = 0
    for i in range(26):
        letter = chr(ord('a') + i)
        items = sorted(best[letter].items(), key=lambda kv: (-kv[1], kv[0]))
        items = items[:MAX_PER_KEY]
        kept += len(items)
        out += struct.pack('<H', len(items))
        for word, w in items:
            wb = word.encode('utf-8')
            out += struct.pack('<H', len(wb)) + wb + struct.pack('<f', w)

    with open(out_path, 'wb') as f:
        f.write(out)

    size = os.path.getsize(out_path)
    print(f'单字条目: {total}, 收录: {kept}, 文件: {size} 字节')
    for letter in ('w', 'z', 's', 'n', 'd'):
        top = sorted(best[letter].items(), key=lambda kv: -kv[1])[:8]
        print(f'  {letter}: ' + ' '.join(w for w, _ in top))
    return 0


if __name__ == '__main__':
    sys.exit(main())

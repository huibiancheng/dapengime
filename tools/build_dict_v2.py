# -*- coding: utf-8 -*-
"""
FST v3 构建器 — 真正可压缩的 DAWG（紧凑布局）

与 v1 的关键区别：
  v1: value(候选表偏移) 存在终止节点，每个词的偏移不同 → 终止态无法合并 → 压缩率 0%
  v2: FST 只存结构 (is_final + 转移)，value 存到独立的排序 key 数组，
      查询时重建 key 后二分查找 → 终止态可合并 → 压缩率 ~76%
  v3: 在 v2 基础上紧凑化（体积再降近半，格式细节见 tools/dictfmt.py）：
      - base.fst: 状态拆成 begin:u32[] + flags:u16[]（bit15=is_final），
                  弧拆成 target:u32[] + label:u8[]，去掉 3 字节对齐 padding
      - keys.bin: 哈希槽 4/3·n 取模；key 按 16 条一块前缀压缩；value 降 u32
      - candidates.bin: 偏移 3 字节（文件 <16MB 时）；块内条数/词长 u8；
                        权重 floor(w*32+0.5) 存 u16（与 tools/build_dict.cpp 一致）

用法: python tools/build_dict_v2.py <lexicon.txt> <base.fst> <candidates.bin> [keys.bin]
"""
import struct
import sys
from collections import defaultdict

import dictfmt


class Node:
    __slots__ = ('arcs', 'final')

    def __init__(self):
        self.arcs = {}
        self.final = False


def build_trie(keys):
    root = Node()
    for key in keys:
        if isinstance(key, str):
            key = key.encode('utf-8')
        cur = root
        for ch in key:
            nxt = cur.arcs.get(ch)
            if nxt is None:
                nxt = Node()
                cur.arcs[ch] = nxt
            cur = nxt
        cur.final = True
    return root


def minimize(root):
    """DAWG 最小化：签名只含 is_final + 转移，不含任何 value"""
    sig_to_id = {}
    states = []  # [(is_final, [(label, target), ...])]

    def visit(node):
        children = [(label, visit(child)) for label, child in sorted(node.arcs.items())]
        sig = (node.final, tuple(children))
        if sig in sig_to_id:
            return sig_to_id[sig]
        idx = len(states)
        sig_to_id[sig] = idx
        states.append((node.final, children))
        return idx

    start = visit(root)
    return states, start


def main():
    if len(sys.argv) < 4:
        print('用法: python build_dict_v2.py <lexicon.txt> <base.fst> <candidates.bin> [keys.bin]')
        return 1

    lex_path, fst_path, cand_path = sys.argv[1], sys.argv[2], sys.argv[3]
    keyindex_path = sys.argv[4] if len(sys.argv) > 4 else cand_path + '.keys'

    groups = defaultdict(list)
    with open(lex_path, 'r', encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            if not line or line.startswith('#'):
                continue
            parts = line.split('\t')
            if len(parts) < 2:
                continue
            py, word = parts[0], parts[1]
            try:
                freq = float(parts[2]) if len(parts) > 2 else 1.0
            except ValueError:
                freq = 1.0
            # 与 tools/build_dict.cpp 对齐：词频先收窄到 float32 再参与
            # 比较/排序/量化，否则 f64 下「权重相等」的判定和排序会和 C++ 端不一致
            freq = struct.unpack('<f', struct.pack('<f', freq))[0]
            if freq <= 0:
                freq = 1.0
            groups[py].append((word, freq))

    if not groups:
        print('词库为空')
        return 1

    offsets, cand_size = dictfmt.write_candidates_v3(cand_path, groups)
    key_values = sorted((py.encode('utf-8'), offsets[py]) for py in offsets)

    # 高频前缀索引：短前缀（z/zh/sh…）的子树有几万个 key，逐次 DFS+hash
    # 会扫全库造成几十毫秒卡顿。构建期按 key 最高权重预存一批截断结果，
    # 运行期 prefix() 命中索引即可 O(log n) 返回，未收录的小前缀照常遍历。
    def _single(w):
        # 与 build_dict.cpp 一致：UTF-8 编码后 3 字节且首字节 0xE4~0xE9
        b = w.encode('utf-8')
        return len(b) == 3 and 0xE4 <= b[0] <= 0xE9
    best_weights = []
    single_weights = []
    for py, _ in key_values:
        entries = groups.get(py.decode('utf-8'), [])
        best_weights.append(max((freq for _, freq in entries), default=0.0))
        single_weights.append(max((freq for w, freq in entries if _single(w)),
                                  default=0.0))
    pf_items, pf_stats = dictfmt.build_prefix_index(key_values, best_weights,
                                                    single_weights)
    prefix_index = dictfmt.write_prefix_index_v1(pf_items)

    root = build_trie([py for py, _ in key_values])
    states, start = minimize(root)
    fst_size = dictfmt.write_fst_v3(fst_path, states, start, prefix_index)
    ki_size = dictfmt.write_keyindex_v3(keyindex_path, key_values)

    def count_nodes(node):
        return 1 + sum(count_nodes(c) for c in node.arcs.values())

    trie_nodes = count_nodes(root)
    print(f'拼音键: {len(key_values)}')
    print(f'trie 节点: {trie_nodes}, DAWG 状态: {len(states)}, '
          f'压缩率: {100 * (1 - len(states) / trie_nodes):.1f}%')
    print(f'base.fst: {fst_size} 字节（含高频前缀索引 {len(prefix_index)} 字节: '
          f'{pf_stats["prefixes"]} 个前缀 / {pf_stats["values"]} 条 key，'
          f'最大深度 {pf_stats["max_depth"]}）')
    print(f'candidates.bin: {cand_size} 字节')
    print(f'keys.bin: {ki_size} 字节')
    return 0


if __name__ == '__main__':
    sys.exit(main())

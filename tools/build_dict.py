# -*- coding: utf-8 -*-
"""
纯 Python 版词典构建器（无需 C++ 编译器）
生成与 C++ build_dict.cpp 完全相同格式的 base.fst + candidates.bin

用法：
  python tools/build_dict.py data/lexicon.txt data/base.fst data/candidates.bin
"""
import struct
import sys
from collections import defaultdict

FST_MAGIC = 0x46454D49  # 'IMEF'
FST_VERSION = 1
CAND_MAGIC = 0x444E4143  # 'CAND'


class Node:
    __slots__ = ('arcs', 'value')

    def __init__(self):
        self.arcs = {}
        self.value = 0


def build_trie(entries):
    root = Node()
    for key, value in entries:
        cur = root
        for ch in key.encode('utf-8'):
            if ch not in cur.arcs:
                cur.arcs[ch] = Node()
            cur = cur.arcs[ch]
        cur.value = value
    return root


def minimize(root):
    """DAWG 最小化：返回 (states, start)
    states[i] = (value, [(label, target), ...])
    """
    sig_to_id = {}
    states = []

    def visit(node):
        children = [(label, visit(child)) for label, child in sorted(node.arcs.items())]
        sig = (node.value, tuple(children))
        if sig in sig_to_id:
            return sig_to_id[sig]
        idx = len(states)
        sig_to_id[sig] = idx
        states.append((node.value, children))
        return idx

    start = visit(root)
    return states, start


def write_fst(path, states, start):
    """写 base.fst：header + states[] + arcs[]"""
    num_states = len(states)
    num_arcs = sum(len(s[1]) for s in states)

    buf = bytearray()
    buf += struct.pack('<IIIIII', FST_MAGIC, FST_VERSION,
                       num_states, num_arcs, start, 0)

    arcs_blob = bytearray()
    for value, children in states:
        arcs_begin = len(arcs_blob) // 8
        buf += struct.pack('<IIQ', arcs_begin, len(children), value)
        for label, target in children:
            arcs_blob += struct.pack('<B3xI', label, target)

    buf += arcs_blob
    with open(path, 'wb') as f:
        f.write(buf)
    return len(buf)


def write_candidates(path, groups):
    """写 candidates.bin，返回 {拼音: 偏移}"""
    n = len(groups)
    header_size = 8 + n * 4
    blob = bytearray()
    offsets = {}

    for py in sorted(groups):
        entries = groups[py]
        entries.sort(key=lambda e: (-e[1], e[0]))
        offsets[py] = header_size + len(blob)
        blob += struct.pack('<I', len(entries))
        for word, weight in entries:
            wb = word.encode('utf-8')
            blob += struct.pack('<H', len(wb))
            blob += wb
            blob += struct.pack('<f', weight)

    with open(path, 'wb') as f:
        f.write(struct.pack('<II', CAND_MAGIC, n))
        for py in sorted(groups):
            f.write(struct.pack('<I', offsets[py]))
        f.write(blob)
    return offsets, header_size + len(blob)


def main():
    if len(sys.argv) < 4:
        print('用法: python build_dict.py <lexicon.txt> <base.fst> <candidates.bin>')
        return 1

    lex_path, fst_path, cand_path = sys.argv[1:4]

    groups = defaultdict(list)
    lineno = 0
    with open(lex_path, 'r', encoding='utf-8') as f:
        for line in f:
            lineno += 1
            line = line.rstrip('\n')
            if not line or line.startswith('#'):
                continue
            parts = line.split('\t')
            if len(parts) < 2:
                continue
            py, word = parts[0], parts[1]
            freq = float(parts[2]) if len(parts) > 2 else 1.0
            if freq <= 0:
                freq = 1.0
            groups[py].append((word, freq))

    if not groups:
        print('词库为空')
        return 1

    offsets, cand_size = write_candidates(cand_path, groups)
    entries = [(py, offsets[py]) for py in sorted(groups)]
    root = build_trie(entries)
    states, start = minimize(root)
    fst_size = write_fst(fst_path, states, start)

    def count_nodes(node):
        return 1 + sum(count_nodes(c) for c in node.arcs.values())

    trie_nodes = count_nodes(root)
    print(f'词库: {lineno} 行, {len(groups)} 个拼音键')
    print(f'trie 节点: {trie_nodes}, DAWG 状态: {len(states)}')
    print(f'已生成: {fst_path} ({fst_size} 字节)')
    print(f'已生成: {cand_path} ({cand_size} 字节)')
    return 0


if __name__ == '__main__':
    sys.exit(main())

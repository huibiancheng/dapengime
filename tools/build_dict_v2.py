# -*- coding: utf-8 -*-
"""
FST v2 构建器 — 真正可压缩的 DAWG

与 v1 的关键区别：
  v1: value(候选表偏移) 存在终止节点，每个词的偏移不同 → 终止态无法合并 → 压缩率 0%
  v2: FST 只存结构 (is_final + 转移)，value 存到独立的排序 key-value 数组，
      查询时重建 key 后二分查找 → 终止态可合并 → 压缩率 ~76%

磁盘格式（小端，全相对偏移，可 mmap）：
  [Header 24B] magic/version=2/num_states/num_arcs/start_state/num_keys
  [State 12B] x num_states   arcs_begin, arcs_count, is_final
  [Arc 8B] x num_arcs        label:u8, pad:3, target:u32
  [KeyOffset u32] x num_keys 按 key 字典序，指向 KeyBlob
  [KeyBlob]                  [key_len:u16][key_bytes][value:u64]

用法: python tools/build_dict_v2.py <lexicon.txt> <base.fst> <candidates.bin>
"""
import struct
import sys
from collections import defaultdict

FST_MAGIC = 0x46454D49  # 'IMEF'
FST_VERSION = 2
CAND_MAGIC = 0x444E4143  # 'CAND'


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


def write_fst(path, states, start):
    num_states = len(states)
    num_arcs = sum(len(s[1]) for s in states)

    buf = bytearray()
    buf += struct.pack('<IIIIII', FST_MAGIC, FST_VERSION,
                       num_states, num_arcs, start, 0)  # reserved = 0

    arcs_blob = bytearray()
    for is_final, children in states:
        arcs_begin = len(arcs_blob) // 8
        buf += struct.pack('<III', arcs_begin, len(children), 1 if is_final else 0)
        for label, target in children:
            arcs_blob += struct.pack('<B3xI', label, target)

    buf += arcs_blob
    with open(path, 'wb') as f:
        f.write(buf)
    return len(buf)


KEYS_MAGIC = 0x59454B49  # 'IKEY'
KEYS_VERSION = 1


def fnv1a(data):
    h = 2166136261
    for c in data:
        h ^= c
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def write_keyindex(path, key_values):
    """写排序 key-value 数组 + 构建期算好的哈希槽，返回字节数。
    key_values: [(key_bytes, offset_u64)] 已排序"""
    n = len(key_values)
    cap = 1
    while cap < n + n // 2 + 1:
        cap <<= 1
    mask = cap - 1
    slots = [0] * cap
    for i, (key, _) in enumerate(key_values):
        h = fnv1a(key) & mask
        while slots[h] != 0:
            h = (h + 1) & mask
        slots[h] = i + 1

    offsets = []
    blob = bytearray()
    for key, value in key_values:
        offsets.append(len(blob))
        blob += struct.pack('<H', len(key))
        blob += key
        blob += struct.pack('<Q', value)

    with open(path, 'wb') as f:
        f.write(struct.pack('<IIII', KEYS_MAGIC, KEYS_VERSION, cap, n))
        f.write(struct.pack('<%dI' % cap, *slots))
        f.write(struct.pack('<%dI' % n, *offsets))
        f.write(blob)
    return 16 + cap * 4 + n * 4 + len(blob)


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
        print('用法: python build_dict_v2.py <lexicon.txt> <base.fst> <candidates.bin>')
        return 1

    lex_path, fst_path, cand_path, keyindex_path = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[3] + '.keys'
    if len(sys.argv) > 4:
        keyindex_path = sys.argv[4]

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
            if freq <= 0:
                freq = 1.0
            groups[py].append((word, freq))

    if not groups:
        print('词库为空')
        return 1

    offsets, cand_size = write_candidates(cand_path, groups)
    key_values = sorted((py.encode('utf-8'), offsets[py]) for py in offsets)

    root = build_trie([py for py, _ in key_values])
    states, start = minimize(root)
    fst_size = write_fst(fst_path, states, start)
    ki_size = write_keyindex(keyindex_path, key_values)

    def count_nodes(node):
        return 1 + sum(count_nodes(c) for c in node.arcs.values())

    trie_nodes = count_nodes(root)
    print(f'拼音键: {len(key_values)}')
    print(f'trie 节点: {trie_nodes}, DAWG 状态: {len(states)}, '
          f'压缩率: {100 * (1 - len(states) / trie_nodes):.1f}%')
    print(f'base.fst: {fst_size} 字节')
    print(f'candidates.bin: {cand_size} 字节')
    print(f'keyindex: {ki_size} 字节')
    return 0


if __name__ == '__main__':
    sys.exit(main())

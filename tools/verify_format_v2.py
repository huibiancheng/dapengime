# -*- coding: utf-8 -*-
"""
验证 FST v2 二进制格式，模拟 C++ FstReader 的三种查询。
v2 查询流程：FST 走结构 → 收集终止态 → DFS 重建完整 key → 二分 key 数组取 value
用法: python tools/verify_format_v2.py data/base_v2.fst data/candidates_v2.bin data/keys_v2.bin
"""
import bisect
import struct
import sys
import time

FST_MAGIC = 0x46454D49
FST_VERSION = 2
CAND_MAGIC = 0x444E4143


class FstV2:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        magic, ver, ns, na, start, _ = struct.unpack_from('<IIIIII', self.data, 0)
        assert magic == FST_MAGIC and ver == FST_VERSION
        self.start = start
        self.states = []
        off = 24
        for _ in range(ns):
            begin, count, final = struct.unpack_from('<III', self.data, off)
            off += 12
            self.states.append((begin, count, bool(final)))
        self.arcs = []
        for _ in range(na):
            label, target = struct.unpack_from('<B3xI', self.data, off)
            off += 8
            self.arcs.append((label, target))
        assert off == len(self.data), f'{off} != {len(self.data)}'

    def walk(self, key):
        cur = self.start
        for ch in key:
            begin, count, _ = self.states[cur]
            found = None
            for i in range(count):
                label, target = self.arcs[begin + i]
                if label == ch:
                    found = target
                    break
            if found is None:
                return None
            cur = found
        return cur

    def descendants(self, node, prefix_bytes):
        """DFS 收集所有终止态的完整 key（重建路径）"""
        out = []
        stack = [(node, prefix_bytes)]
        while stack:
            n, path = stack.pop()
            begin, count, final = self.states[n]
            if final:
                out.append(path)
            for i in range(count):
                label, target = self.arcs[begin + i]
                stack.append((target, path + bytes([label])))
        return out

    def fuzzy_keys(self, key_bytes, max_edit):
        """Levenshtein DP + DFS，返回 (完整key, 距离)"""
        m = len(key_bytes)
        init = list(range(m + 1))
        stack = [(self.start, init, b'')]
        seen = set()
        out = []
        while stack:
            node, dp, path = stack.pop()
            sk = (node, tuple(dp))
            if sk in seen:
                continue
            seen.add(sk)
            begin, count, final = self.states[node]
            if final and dp[m] <= max_edit:
                out.append((path, dp[m]))
            for i in range(count):
                label, target = self.arcs[begin + i]
                ndp = [dp[0] + 1]
                for j in range(1, m + 1):
                    sub = dp[j - 1] + (0 if key_bytes[j - 1] == label else 1)
                    ndp.append(min(sub, dp[j] + 1, ndp[j - 1] + 1))
                if min(ndp) <= max_edit:
                    stack.append((target, ndp, path + bytes([label])))
        return out


class KeyIndex:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        self.n = struct.unpack_from('<I', self.data, 0)[0]
        self.offsets = list(struct.unpack_from(f'<{self.n}I', self.data, 4))
        self.keys = []
        self.values = []
        base = 4 + self.n * 4
        for o in self.offsets:
            p = base + o
            ln = struct.unpack_from('<H', self.data, p)[0]
            self.keys.append(self.data[p + 2:p + 2 + ln])
            self.values.append(struct.unpack_from('<Q', self.data, p + 2 + ln)[0])
        assert self.keys == sorted(self.keys), 'key 数组未排序'

    def get(self, key):
        i = bisect.bisect_left(self.keys, key)
        return self.values[i] if i < self.n and self.keys[i] == key else 0

    def find_prefix(self, key):
        """返回以 key 开头的 [start, end) 区间"""
        lo = bisect.bisect_left(self.keys, key)
        hi = bisect.bisect_right(self.keys, key + b'\xff')
        return lo, hi


class CandReader:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        magic, n = struct.unpack_from('<II', self.data, 0)
        assert magic == CAND_MAGIC
        self.offsets = list(struct.unpack_from(f'<{n}I', self.data, 8))

    def get(self, offset):
        n = struct.unpack_from('<I', self.data, offset)[0]
        pos = offset + 4
        out = []
        for _ in range(n):
            ln = struct.unpack_from('<H', self.data, pos)[0]
            pos += 2
            word = self.data[pos:pos + ln].decode('utf-8')
            pos += ln
            weight = struct.unpack_from('<f', self.data, pos)[0]
            pos += 4
            out.append((word, weight))
        return out


def main():
    fst = FstV2(sys.argv[1])
    cand = CandReader(sys.argv[2])
    ki = KeyIndex(sys.argv[3])

    print(f'FST: {len(fst.states)} 状态, {len(fst.arcs)} 弧')
    print(f'KeyIndex: {ki.n} 个 key')
    print(f'候选表: {len(cand.offsets)} 个拼音键\n')

    # 精确查询
    for key in [b'zhongwen', b'zhongguo', b'fazhan', b'chongqing']:
        node = fst.walk(key)
        assert node is not None and fst.states[node][2], f'精确查询失败: {key}'
        v = ki.get(key)
        assert v != 0
        words = [w for w, _ in cand.get(v)][:4]
        print(f'[OK] 精确 {key.decode():12} -> {words}')

    # 前缀查询（重建 key + 二分）
    t = time.time()
    node = fst.walk(b'zhong')
    keys = fst.descendants(node, b'zhong')
    words = sorted({w for k in keys for w, _ in cand.get(ki.get(k))})
    print(f'[OK] 前缀 zhong -> {len(keys)} 个拼音键, {len(words)} 个词 '
          f'(前8: {words[:8]}) [{1000*(time.time()-t):.0f}ms]')
    assert '中国' in words and '中文' in words

    # 模糊查询
    for q, k, expect in [(b'zhog', 1, '中'), (b'zhongwe', 1, '中文')]:
        hits = fst.fuzzy_keys(q, k)
        words = {w for key, d in hits for w, _ in cand.get(ki.get(key))}
        print(f'[OK] 模糊 {q.decode()}(d={k}) -> {len(words)} 词, 含 {expect}: {expect in words}')
        assert expect in words

    print('\nFST v2 格式与三种查询全部验证通过。')


if __name__ == '__main__':
    main()

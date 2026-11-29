# -*- coding: utf-8 -*-
"""
验证生成的二进制文件格式正确，并模拟 C++ FstReader 的三种查询。
用法: python tools/verify_format.py data/base.fst data/candidates.bin
"""
import struct
import sys

FST_MAGIC = 0x46454D49
CAND_MAGIC = 0x444E4143


class FstReader:
    def __init__(self, path):
        with open(path, 'rb') as f:
            data = f.read()
        magic, version, ns, na, start, _ = struct.unpack_from('<IIIIII', data, 0)
        assert magic == FST_MAGIC, f'magic 错误: {magic:#x}'
        assert version == 1, f'版本错误: {version}'
        self.start = start
        self.states = []
        off = 24
        for _ in range(ns):
            begin, count, value = struct.unpack_from('<IIQ', data, off)
            off += 16
            self.states.append((begin, count, value))
        self.arcs = []
        for _ in range(na):
            label, target = struct.unpack_from('<B3xI', data, off)
            off += 8
            self.arcs.append((label, target))
        assert off == len(data), f'文件大小不匹配: {off} != {len(data)}'

    def walk(self, key):
        cur = self.start
        for ch in key.encode('utf-8'):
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

    def exact(self, key):
        node = self.walk(key)
        return self.states[node][2] if node is not None else 0

    def prefix(self, key):
        node = self.walk(key)
        if node is None:
            return []
        out, seen, stack = [], set(), [node]
        while stack:
            n = stack.pop()
            if n in seen:
                continue
            seen.add(n)
            begin, count, value = self.states[n]
            if value:
                out.append(value)
            for i in range(count):
                stack.append(self.arcs[begin + i][1])
        return out

    def fuzzy(self, key, max_edit):
        m = len(key)
        init = list(range(m + 1))
        stack = [(self.start, init)]
        seen = {(self.start, tuple(init))}
        out = []
        while stack:
            node, dp = stack.pop()
            begin, count, value = self.states[node]
            if value and dp[m] <= max_edit:
                out.append((value, dp[m]))
            for i in range(count):
                label, target = self.arcs[begin + i]
                ndp = [dp[0] + 1]
                for j in range(1, m + 1):
                    sub = dp[j-1] + (0 if ord(key[j-1]) == label else 1)
                    ndp.append(min(sub, dp[j] + 1, ndp[j-1] + 1))
                if min(ndp) > max_edit:
                    continue
                k = (target, tuple(ndp))
                if k not in seen:
                    seen.add(k)
                    stack.append((target, ndp))
        return out


class CandReader:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        magic, n = struct.unpack_from('<II', self.data, 0)
        assert magic == CAND_MAGIC, f'magic 错误: {magic:#x}'
        self.offsets = list(struct.unpack_from(f'<{n}I', self.data, 8))

    def get(self, offset):
        assert offset < len(self.data), f'偏移越界: {offset}'
        n = struct.unpack_from('<I', self.data, offset)[0]
        pos = offset + 4
        out = []
        for _ in range(n):
            ln = struct.unpack_from('<H', self.data, pos)[0]
            pos += 2
            word = self.data[pos:pos+ln].decode('utf-8')
            pos += ln
            weight = struct.unpack_from('<f', self.data, pos)[0]
            pos += 4
            out.append((word, weight))
        return out


def main():
    fst = FstReader(sys.argv[1])
    cand = CandReader(sys.argv[2])

    print(f'FST: {len(fst.states)} 状态, {len(fst.arcs)} 弧')
    print(f'候选表: {len(cand.offsets)} 个拼音键\n')

    v = fst.exact('zhongwen')
    print(f"[OK] 精确查询 zhongwen -> offset {v}")
    assert v != 0

    vals = fst.prefix('zhong')
    words = sorted({w for o in vals for w, _ in cand.get(o)})
    print(f'[OK] 前缀查询 zhong -> {words}')

    vals = fst.fuzzy('zhog', 1)
    words = sorted({w for o, d in vals for w, _ in cand.get(o)})
    print(f'[OK] 模糊查询 zhog(d=1) -> {words}')
    assert '中' in words

    vals = fst.fuzzy('zhongwe', 1)
    words = sorted({w for o, d in vals for w, _ in cand.get(o)})
    print(f'[OK] 模糊查询 zhongwe(d=1) -> {words}')
    assert '中文' in words

    print('\n二进制格式验证全部通过。')


if __name__ == '__main__':
    main()

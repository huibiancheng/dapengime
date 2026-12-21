# -*- coding: utf-8 -*-
"""
验证词典 v3 二进制格式（base.fst / candidates.bin / keys.bin），
用 Python 模拟 C++ FstReader 的精确/前缀/模糊三种查询，并逐项校验布局不变量。

布局定义见 tools/dictfmt.py 头部注释（与 core/src/ime_fst.cpp、ime_core.cpp 对齐）。

用法: python tools/verify_format_v2.py data/base.fst data/candidates.bin data/keys.bin
"""
import bisect
import struct
import sys
import time

FST_MAGIC = 0x46454D49
FST_VERSION = 3
PREFIX_MAGIC = 0x58465049
PREFIX_VERSION = 1
CAND_MAGIC = 0x334E4143
KEYS_MAGIC = 0x59454B49
KEYS_VERSION = 3
WEIGHT_SCALE = 32.0


class FstV3:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        d = self.data
        magic, ver, ns, na, start, reserved = struct.unpack_from('<IIIIII', d, 0)
        assert magic == FST_MAGIC and ver == FST_VERSION, '不是 IMEF v3'
        need = 24 + ns * 6 + na * 5
        assert len(d) >= need, f'文件长度 {len(d)} < 最小长度 {need}'
        off = 24
        self.begins = struct.unpack_from(f'<{ns}I', d, off); off += ns * 4
        self.flags = struct.unpack_from(f'<{ns}H', d, off); off += ns * 2
        self.targets = struct.unpack_from(f'<{na}I', d, off); off += na * 4
        self.labels = d[off:off + na]
        self.start = start
        self.ns = ns
        self.reserved = reserved
        # 可选高频前缀索引（IPFX）：追加在 FST 数据之后，reserved 指向起点
        self.prefix_entries = []   # [(prefix_bytes, [candidate_offset, ...])]
        self.prefix_count = 0
        if reserved != 0:
            assert reserved == need, f'reserved={reserved} 应紧接 FST 数据（{need}）'
            assert len(d) >= reserved + 16, '前缀索引头越界'
            pm, pv, pcnt, pres = struct.unpack_from('<4I', d, reserved)
            assert pm == PREFIX_MAGIC and pv == PREFIX_VERSION and pres == 0, \
                '前缀索引头非法'
            end_offs = reserved + 16 + pcnt * 4
            assert end_offs <= len(d), '前缀索引偏移表越界'
            offs = struct.unpack_from(f'<{pcnt}I', d, reserved + 16)
            prev = None
            for eo in offs:
                p = reserved + eo
                assert reserved <= p < len(d), f'前缀条目越界 {eo}'
                plen = d[p]
                assert 1 <= plen <= 255, f'前缀长度非法 {plen}'
                pref = d[p + 1:p + 1 + plen]
                p += 1 + plen
                assert p < len(d), '前缀条目截断'
                n = d[p]; p += 1
                assert n > 0, f'空前缀条目 {pref}'
                assert p + n * 4 <= len(d), '前缀值数组越界'
                vals = list(struct.unpack_from(f'<{n}I', d, p))
                if prev is not None:
                    assert prev < pref, f'前缀条目未按字典序: {prev} -> {pref}'
                prev = pref
                self.prefix_entries.append((pref, vals))
            self.prefix_count = pcnt
        elif len(d) != need:
            raise AssertionError(f'文件长度 {len(d)} != 期望 {need}（无前缀索引却有多余字节）')
        for i in range(ns):
            cnt = self.flags[i] & 0x7FFF
            assert self.begins[i] + cnt <= na, f'状态 {i} 弧越界'
        # 弧区间按状态顺序首尾相接
        cursor = 0
        for i in range(ns):
            assert self.begins[i] == cursor, f'状态 {i} begin 不连续'
            cursor += self.flags[i] & 0x7FFF
        assert cursor == na

    def arcs_of(self, node):
        b = self.begins[node]
        c = self.flags[node] & 0x7FFF
        return self.labels[b:b + c], self.targets[b:b + c]

    def is_final(self, node):
        return bool(self.flags[node] & 0x8000)

    def walk(self, key):
        cur = self.start
        for ch in key:
            labels, targets = self.arcs_of(cur)
            idx = labels.find(bytes((ch,)))
            if idx < 0:
                return None
            cur = targets[idx]
        return cur

    def descendants(self, node, prefix_bytes):
        out = []
        stack = [(node, prefix_bytes)]
        while stack:
            n, path = stack.pop()
            if self.is_final(n):
                out.append(path)
            labels, targets = self.arcs_of(n)
            for i in range(len(labels)):
                stack.append((targets[i], path + bytes((labels[i],))))
        return out

    def fuzzy_keys(self, key_bytes, max_edit):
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
            if self.is_final(node) and dp[m] <= max_edit:
                out.append((path, dp[m]))
            labels, targets = self.arcs_of(node)
            for i in range(len(labels)):
                label = labels[i]
                ndp = [dp[0] + 1]
                for j in range(1, m + 1):
                    sub = dp[j - 1] + (0 if key_bytes[j - 1] == label else 1)
                    ndp.append(min(sub, dp[j] + 1, ndp[j - 1] + 1))
                if min(ndp) <= max_edit:
                    stack.append((targets[i], ndp, path + bytes((label,))))
        return out


class KeyIndex:
    def __init__(self, path):
        with open(path, 'rb') as f:
            d = f.read()
        magic, ver, n, cap, bsz, nblocks = struct.unpack_from('<6I', d, 0)
        assert magic == KEYS_MAGIC and ver == KEYS_VERSION, '不是 IKEY v3'
        assert nblocks == (n + bsz - 1) // bsz
        assert cap > n
        slots_off = 24
        boffs_off = slots_off + cap * 4
        blob_off = boffs_off + nblocks * 4
        assert len(d) >= blob_off
        self.slots = struct.unpack_from(f'<{cap}I', d, slots_off)
        boffs = struct.unpack_from(f'<{nblocks}I', d, boffs_off)
        self.cap = cap

        self.keys = []
        self.values = []
        self.block_keys = []
        for b in range(nblocks):
            p = blob_off + boffs[b]
            end = min(n, (b + 1) * bsz)
            block = []
            cur = bytearray()
            for i in range(b * bsz, end):
                pl, sl = d[p], d[p + 1]
                p += 2
                assert pl <= len(cur)
                del cur[pl:]
                cur += d[p:p + sl]
                p += sl
                val, = struct.unpack_from('<I', d, p)
                p += 4
                block.append((bytes(cur), val))
            self.block_keys.append(block)
            for k, v in block:
                self.keys.append(k)
                self.values.append(v)
        assert len(self.keys) == n
        assert self.keys == sorted(self.keys), 'key 数组未排序'

        # 校验哈希槽：每个非空槽指向的 key，用同一套 fnv1a%cap 必须正好落在该槽
        self._verify_slots()
        print(f'  keys.bin: n={n}, cap={cap}, 负载={n / cap:.2%}, 块大小={bsz}')

    @staticmethod
    def _fnv1a(data):
        h = 2166136261
        for c in data:
            h ^= c
            h = (h * 16777619) & 0xFFFFFFFF
        return h

    def _verify_slots(self):
        """开放寻址线性探测：每条 key 从它的 home 槽出发必须能找到自己。"""
        cap = self.cap
        slots = self.slots
        for idx, key in enumerate(self.keys):
            h = self._fnv1a(key) % cap
            probes = 0
            while True:
                slot = slots[h]
                assert slot != 0, f'key[{idx}] 在槽表里找不到（探测链断了）'
                if slot == idx + 1:
                    break
                h = h + 1 if h + 1 < cap else 0
                probes += 1
                assert probes <= cap, f'key[{idx}] 探测死循环'

    def get(self, key):
        i = bisect.bisect_left(self.keys, key)
        return self.values[i] if i < len(self.keys) and self.keys[i] == key else 0

    def get_via_slots(self, key):
        """按 C++ 的方式走哈希槽找 key（校验没有漏放/错放）"""
        cap = self.cap
        h = self._fnv1a(key) % cap
        for _ in range(cap):
            slot = self.slots[h]
            if slot == 0:
                return 0
            idx = slot - 1
            if self.keys[idx] == key:
                return self.values[idx]
            h = h + 1 if h + 1 < cap else 0
        return 0

    def find_prefix(self, key):
        lo = bisect.bisect_left(self.keys, key)
        hi = bisect.bisect_right(self.keys, key + b'\xff')
        return lo, hi


class CandReader:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        d = self.data
        magic, n, off_bytes = struct.unpack_from('<III', d, 0)
        assert magic == CAND_MAGIC, '不是 CAN3'
        assert off_bytes in (3, 4)
        self.n = n
        self.off_bytes = off_bytes
        self.offsets = []
        for i in range(n):
            p = 12 + i * off_bytes
            self.offsets.append(int.from_bytes(d[p:p + off_bytes], 'little'))
        assert all(12 + n * off_bytes <= o < len(d) for o in self.offsets)

    def get(self, offset):
        d = self.data
        assert offset < len(d)
        p = offset
        n = d[p]
        p += 1
        if n == 255:
            n, = struct.unpack_from('<I', d, p)
            p += 4
        out = []
        for _ in range(n):
            ln = d[p]
            p += 1
            if ln == 255:
                ln, = struct.unpack_from('<I', d, p)
                p += 4
            word = d[p:p + ln].decode('utf-8')
            p += ln
            q, = struct.unpack_from('<H', d, p)
            p += 2
            out.append((word, q / WEIGHT_SCALE))
        return out


def main():
    if len(sys.argv) < 4:
        print('用法: python tools/verify_format_v2.py <base.fst> <candidates.bin> <keys.bin>')
        return 1
    fst = FstV3(sys.argv[1])
    cand = CandReader(sys.argv[2])
    ki = KeyIndex(sys.argv[3])

    print(f'FST: {fst.ns} 状态, {len(fst.targets)} 弧')
    print(f'KeyIndex: {len(ki.keys)} 个 key')
    print(f'候选表: {cand.n} 个拼音键 ({cand.off_bytes} 字节偏移)')
    if fst.prefix_count:
        # 高频前缀索引校验：条目值必须是合法候选偏移、属于该前缀下的 key，
        # 前缀本身是 key 时必须包含精确 key 的值（保留精确匹配置顶语义）。
        val_to_key = {v: k for k, v in zip(ki.keys, ki.values)}
        nvals = 0
        for pref, vals in fst.prefix_entries:
            lo, hi = ki.find_prefix(pref)
            assert hi - lo > 256, f'前缀 {pref!r} 子树只有 {hi - lo} 个 key，不该进索引'
            for v in vals:
                assert v in val_to_key, f'前缀 {pref!r} 指向不存在的候选偏移 {v}'
                assert val_to_key[v].startswith(pref), \
                    f'前缀 {pref!r} 的值 {val_to_key[v]!r} 不属于该前缀'
                nvals += 1
            if pref in ki.keys:
                assert ki.get(pref) in vals, f'前缀 {pref!r} 缺少精确 key 的值'
        print(f'前缀索引: {fst.prefix_count} 个高扇出前缀, {nvals} 条高权重 key')
    print()

    # 精确查询
    for key in [b'zhongwen', b'zhongguo', b'fazhan', b'chongqing']:
        node = fst.walk(key)
        assert node is not None and fst.is_final(node), f'精确查询失败: {key}'
        v = ki.get(key)
        assert v != 0 and v == ki.get_via_slots(key), f'key 查询不一致: {key}'
        words = [w for w, _ in cand.get(v)][:4]
        print(f'[OK] 精确 {key.decode():12} -> {words}')

    # 前缀查询（重建 key + 二分/哈希）
    t = time.time()
    node = fst.walk(b'zhong')
    keys = fst.descendants(node, b'zhong')
    for k in keys:
        assert ki.get_via_slots(k) == ki.get(k), f'哈希槽未命中: {k}'
    words = sorted({w for k in keys for w, _ in cand.get(ki.get(k))})
    print(f'[OK] 前缀 zhong -> {len(keys)} 个拼音键, {len(words)} 个词 '
          f'(前8: {words[:8]}) [{1000 * (time.time() - t):.0f}ms]')
    assert '中国' in words and '中文' in words

    # 前缀索引查询（模拟运行时：命中索引的前缀直接返回条目里的候选偏移）
    if fst.prefix_entries:
        pref_map = {p: vals for p, vals in fst.prefix_entries}
        for q in [b'zh', b'sh', b'zhong', b'zhongguo']:
            vals = pref_map.get(q)
            assert vals is not None, f'高扇出前缀 {q!r} 未进索引'
            words = sorted({w for v in vals for w, _ in cand.get(v)})
            print(f'[OK] 前缀索引 {q.decode():10} -> {len(vals)} 条 key, '
                  f'{len(words)} 个词 (含 中={("中" in words)})')
            assert len(words) > 0
        assert any('中国' in {w for v in pref_map[b'zhongguo']
                              for w, _ in cand.get(v)} for _ in [0])

    # 模糊查询
    for q, k, expect in [(b'zhog', 1, '中'), (b'zhongwe', 1, '中文')]:
        hits = fst.fuzzy_keys(q, k)
        words = {w for key, d in hits for w, _ in cand.get(ki.get(key))}
        print(f'[OK] 模糊 {q.decode()}(d={k}) -> {len(words)} 词, 含 {expect}: {expect in words}')
        assert expect in words

    print('\nFST/keys/candidates v3 格式与三种查询全部验证通过。')
    return 0


if __name__ == '__main__':
    sys.exit(main())

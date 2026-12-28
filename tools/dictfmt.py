# -*- coding: utf-8 -*-
"""词典二进制格式 v3 的构建/回读工具（与 C++ 读端 core/src/ime_fst.cpp、ime_core.cpp 对应）。

v3 文件一览（小端，可 mmap）：
  base.fst
    [FstHeader 24B] magic='IMEF', version=3, num_states, num_arcs, start_state, reserved
    reserved = 前缀索引在文件中的绝对偏移（0=无该可选段）
    [u32 state_begin[num_states]]
    [u16 state_flags[num_states]]   bit15=is_final，低 15 位=arcs_count
    [u32 arc_target[num_arcs]]
    [u8  arc_label[num_arcs]]
    [可选] 高频前缀索引（reserved 指向此处，见 write_prefix_index_v1）:
      [u32 magic='IPFX'][u32 version=1][u32 count][u32 reserved=0]
      [u32 entry_offsets[count]]      相对索引起点的偏移，按前缀字典序
      entry: [u8 plen][prefix bytes][u8 n][u32 values[n]]   (候选表偏移)
  keys.bin
    [u32 magic='IKEY'][u32 version=3][u32 n][u32 cap][u32 block_size][u32 nblocks]
    [u32 slots[cap]]                 fnv1a32(key) % cap，0=空，否则 key 下标+1
    [u32 block_offsets[nblocks]]
    blob: 每块最多 block_size 条，每条 [u8 prefix_len][u8 suffix_len][suffix][u32 value]
  candidates.bin
    [u32 magic='CAN3'][u32 count][u32 off_bytes(3/4)]
    [offsets: count x off_bytes]
    blob: 块 [u8 n]（n==255 时后跟 u32），
          每条 [u8 len]（len==255 时后跟 u32）+ word + [u16 weight=floor(w*32+0.5)]
  abbrev.bin
    [u32 magic='ABB3'][u32 count][u32 off_bytes(3/4)]
    [offsets: count x off_bytes]     按 key 字典序，指向块
    块: [u8 keylen][key][u8 n]（n==255 后跟 u32）
        n x { [u32 ref], [u16 weight=floor(w*32+0.5)] }，ref=(keyidx<<8)|ordinal
"""
import heapq
import math
import os
import struct

FST_MAGIC = 0x46454D49      # 'IMEF'
FST_VERSION_V2 = 2
FST_VERSION_V3 = 3

KEYS_MAGIC = 0x59454B49     # 'IKEY'
KEYS_VERSION_LEGACY = 1
KEYS_VERSION_V3 = 3
KEYS_BLOCK = 16

CAND_MAGIC_V2 = 0x444E4143  # 'CAND'
CAND_MAGIC_V3 = 0x334E4143  # 'CAN3'

PREFIX_MAGIC = 0x58465049    # 'IPFX'
PREFIX_VERSION = 1
PREFIX_THRESHOLD = 256       # 子树 key 数超过该值的前缀进入索引（截断保护基准）
PREFIX_SHORT_LEN = 2         # 前缀长度 <= 2 用大上限，其余用小上限
PREFIX_MAX_SHORT = 128
PREFIX_MAX_LONG = 64
PREFIX_SINGLE_RESERVE = 64   # 短前缀额外保留的高频单字 key（zh→中/这/只…）

ABBREV_MAGIC_V1 = 0x52424241  # 'ABBR'
ABBREV_MAGIC_V2 = 0x32424241  # 'ABB2'
ABBREV_MAGIC_V3 = 0x33424241  # 'ABB3'

WEIGHT_SCALE = 32.0
WEIGHT_MAX = 65535
REF_KEY_SHIFT = 8
REF_ORD_MASK = 0xFF


def fnv1a(data):
    h = 2166136261
    for c in data:
        h ^= c
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def quant_weight(w):
    """权重定点化：先收窄到 float32，再 floor(w*32+0.5)（四舍五入、恰好 0.5 进位），
    与 tools/build_dict.cpp 的 quant_weight 逐位一致。越界直接报错，不静默截断。"""
    w32 = struct.unpack('<f', struct.pack('<f', w))[0]
    q = int(math.floor(w32 * WEIGHT_SCALE + 0.5))
    if q < 0 or q > WEIGHT_MAX:
        raise ValueError('权重 %r 超出 u16 定点范围（0~2047.97）' % (w,))
    return q


# --------------------------------------------------------------------------
# 写出：base.fst / keys.bin / candidates.bin / abbrev.bin
# --------------------------------------------------------------------------

def write_fst_v3(path, states, start, prefix_index=b''):
    """states: [(is_final, [(label, target), ...]), ...]，nodes 顺序即状态号。
    prefix_index 非空时追加在 FST 数据之后，header.reserved 指向其起点。"""
    ns = len(states)
    na = sum(len(s[1]) for s in states)
    begins = []
    flags = []
    targets = []
    labels = bytearray()
    cursor = 0
    for is_final, children in states:
        if len(children) >= 0x8000:
            raise ValueError('单状态弧数超出 u16 上限')
        begins.append(cursor)
        flags.append(len(children) | (0x8000 if is_final else 0))
        cursor += len(children)
        for label, target in children:
            if target >= 1 << 32:
                raise ValueError('arc target 超出 u32')
            labels.append(label & 0xFF)
            targets.append(target)
    fst_size = 24 + ns * 6 + na * 5
    reserved = fst_size if prefix_index else 0
    buf = bytearray()
    buf += struct.pack('<IIIIII', FST_MAGIC, FST_VERSION_V3, ns, na, start, reserved)
    buf += struct.pack('<%dI' % ns, *begins)
    buf += struct.pack('<%dH' % ns, *flags)
    buf += struct.pack('<%dI' % na, *targets) if na else b''
    buf += labels
    if prefix_index:
        buf += prefix_index
    with open(path, 'wb') as f:
        f.write(buf)
    return len(buf)


def write_keyindex_v3(path, key_values, block_size=KEYS_BLOCK):
    """key_values: [(key_bytes, value), ...] 已按 key 字典序。返回字节数。"""
    n = len(key_values)
    cap = n + n // 3 + 1 if n else 1
    slots = [0] * cap
    for i, (key, _) in enumerate(key_values):
        if len(key) > 255:
            raise ValueError('拼音 key 超过 255 字节: %r' % (key,))
        v = key_values[i][1]
        if v >= 1 << 32:
            raise ValueError('候选偏移超出 u32: %r' % (v,))
        h = fnv1a(key) % cap
        while slots[h] != 0:
            h += 1
            if h == cap:
                h = 0
        slots[h] = i + 1

    nblocks = (n + block_size - 1) // block_size if n else 0
    blob = bytearray()
    boffs = []
    for b in range(nblocks):
        boffs.append(len(blob))
        end = min(n, (b + 1) * block_size)
        prev = b''
        for i in range(b * block_size, end):
            key, value = key_values[i]
            pfx = 0
            if i > b * block_size:
                m = min(len(prev), len(key))
                while pfx < m and prev[pfx] == key[pfx]:
                    pfx += 1
            sfx = len(key) - pfx
            if sfx > 255:
                raise ValueError('key 前缀压缩后后缀超过 255: %r' % (key,))
            blob += bytes((pfx, sfx)) + key[pfx:] + struct.pack('<I', value)
            prev = key

    with open(path, 'wb') as f:
        f.write(struct.pack('<6I', KEYS_MAGIC, KEYS_VERSION_V3, n, cap,
                            block_size, nblocks))
        f.write(struct.pack('<%dI' % cap, *slots))
        if boffs:
            f.write(struct.pack('<%dI' % nblocks, *boffs))
        f.write(blob)
    return 24 + cap * 4 + nblocks * 4 + len(blob)


def write_candidates_v3(path, groups):
    """groups: {拼音: [(word, weight), ...]}。返回 ({拼音: 偏移}, 字节数)。"""
    pys = sorted(groups)
    n = len(pys)
    blocks = []
    for py in pys:
        entries = sorted(groups[py], key=lambda e: (-e[1], e[0]))
        b = bytearray()
        if len(entries) >= 255:
            b += bytes((255,)) + struct.pack('<I', len(entries))
        else:
            b += bytes((len(entries),))
        for word, weight in entries:
            wb = word.encode('utf-8')
            if len(wb) >= 255:
                raise ValueError('候选词超过 254 字节: %r' % (word,))
            b += bytes((len(wb),)) + wb + struct.pack('<H', quant_weight(weight))
        blocks.append(bytes(b))
    blob = b''.join(blocks)
    off_bytes = 3
    header = 12 + n * off_bytes
    if header + len(blob) >= (1 << 24):
        off_bytes = 4
        header = 12 + n * off_bytes
    offsets = {}
    offs_arr = bytearray()
    cur = header
    for py, b in zip(pys, blocks):
        offsets[py] = cur
        offs_arr += cur.to_bytes(off_bytes, 'little')
        cur += len(b)
    with open(path, 'wb') as f:
        f.write(struct.pack('<III', CAND_MAGIC_V3, n, off_bytes))
        f.write(offs_arr)
        f.write(blob)
    return offsets, header + len(blob)


def build_prefix_index(key_values, best_weights, single_weights=None,
                       threshold=PREFIX_THRESHOLD,
                       max_short=PREFIX_MAX_SHORT,
                       max_long=PREFIX_MAX_LONG,
                       single_reserve=PREFIX_SINGLE_RESERVE):
    """为高扇出前缀构建"高频优先"截断索引。

    key_values: 已按 key 字典序的 [(key_bytes, value), ...]
    best_weights: 与 key_values 等长，每个 key 候选块里的最高权重
    single_weights: 与 key_values 等长，每个 key 候选块里单字候选的最高权重
    返回 (items, stats)；items 为按前缀字典序的 [(prefix_bytes, [value, ...])]。
    只收录子树 key 数 > threshold 的前缀；每个前缀保留权重最高的
    max_short/max_long 个 key（按 key 最高权重降序），长度 <= 2 的前缀
    额外保留 single_reserve 个单字权重最高的 key（否则像 zhong 这种
    "整块最高词权不如一堆长词"的音节 key 会被挤出 zh 的截断结果，
    短前缀下看不到 中/这/只 等常用字），并强制包含前缀本身对应的精确
    key（如果存在），以保留精确匹配置顶语义。
    """
    n = len(key_values)
    if n == 0:
        return [], {'prefixes': 0, 'values': 0, 'max_depth': 0}
    items = []
    max_depth = [0]

    def topk(lo, hi, k, weights=None):
        w = best_weights if weights is None else weights
        # heapq.nlargest 的 key 取 (权重, -下标)：权重大优先，同权重 key 小优先
        sel = heapq.nlargest(k, range(lo, hi), key=lambda i: (w[i], -i))
        sel.sort(key=lambda i: (-w[i], i))
        return sel

    def walk(prefix, lo, hi):
        k = max_short if len(prefix) <= PREFIX_SHORT_LEN else max_long
        sel = topk(lo, hi, k)
        if len(prefix) <= PREFIX_SHORT_LEN and single_weights is not None:
            chosen = set(sel)
            extra = [i for i in range(lo, hi)
                     if single_weights[i] > 0.0 and i not in chosen]
            extra.sort(key=lambda i: (-single_weights[i], i))
            sel = sel + extra[:single_reserve]
        vals = [key_values[i][1] for i in sel]
        # 精确 key 即使词频不够高也要带上
        if key_values[lo][0] == prefix and lo not in set(sel):
            vals.insert(0, key_values[lo][1])
        items.append((prefix, vals))
        if len(prefix) > max_depth[0]:
            max_depth[0] = len(prefix)
        plen = len(prefix)
        i = lo
        while i < hi:
            kb = key_values[i][0]
            if len(kb) > plen:
                ch = kb[plen]
                j = i + 1
                while (j < hi and len(key_values[j][0]) > plen and
                       key_values[j][0][plen] == ch):
                    j += 1
                if j - i > threshold:
                    walk(prefix + bytes((ch,)), i, j)
                i = j
            else:
                i += 1   # 前缀本身这个精确 key

    i = 0
    while i < n:
        ch = key_values[i][0][0]
        j = i + 1
        while j < n and key_values[j][0][0] == ch:
            j += 1
        if j - i > threshold:
            walk(bytes((ch,)), i, j)
        i = j

    items.sort(key=lambda kv: kv[0])
    nvals = sum(len(v) for _, v in items)
    return items, {'prefixes': len(items), 'values': nvals,
                   'max_depth': max_depth[0]}


def write_prefix_index_v1(items):
    """序列化高频前缀索引（布局见模块头注释）。返回 bytes。"""
    items = [(p, v) for p, v in items if v]
    cnt = len(items)
    header_size = 16
    base = header_size + cnt * 4
    entries = bytearray()
    offs = []
    for prefix, values in items:
        if len(prefix) == 0 or len(prefix) > 255:
            raise ValueError('前缀长度非法: %r' % (prefix,))
        if len(values) >= 255:
            raise ValueError('前缀候选数超出 u8: %r (%d)' % (prefix, len(values)))
        offs.append(base + len(entries))
        entries += bytes((len(prefix),)) + prefix + bytes((len(values),))
        for v in values:
            if v >= 1 << 32:
                raise ValueError('候选偏移超出 u32: %r' % (v,))
            entries += struct.pack('<I', v)
    buf = bytearray()
    buf += struct.pack('<IIII', PREFIX_MAGIC, PREFIX_VERSION, cnt, 0)
    if cnt:
        buf += struct.pack('<%dI' % cnt, *offs)
    buf += entries
    return bytes(buf)


def write_abbrev_v3(path, groups, key_index, block_words):
    """groups: {简拼键: [(word, weight, py), ...]}。
    key_index: {py: keyidx}；block_words: [ [word(按候选表序号), ...], ... ]。
    返回字节数。"""
    keys = sorted(groups)
    blocks = []
    for key in keys:
        items = sorted(groups[key], key=lambda x: (-x[1], x[0]))
        kb = key.encode('ascii')
        if len(kb) > 255:
            raise ValueError('简拼键超过 255 字节: %r' % (key,))
        if len(items) >= 255:
            raise ValueError('简拼键候选数超出 u8 上限: %r' % (key,))
        b = bytearray()
        b += bytes((len(kb),)) + kb + bytes((len(items),))
        for word, weight, py in items:
            ki = key_index.get(py)
            if ki is None:
                raise KeyError('候选指向不存在的拼音 key: %r (%r)' % (py, word))
            try:
                ordi = block_words[ki].index(word)
            except ValueError:
                raise KeyError('候选词不在候选表该拼音块内: %r (%r)' % (word, py))
            if ordi > REF_ORD_MASK:
                raise ValueError('候选序号超出 u8: %r (%r) ord=%d' % (word, py, ordi))
            b += struct.pack('<IH', (ki << REF_KEY_SHIFT) | ordi,
                             quant_weight(weight))
        blocks.append(bytes(b))
    n = len(blocks)
    header = 12 + n * 3
    if header + sum(len(b) for b in blocks) >= (1 << 24):
        header = 12 + n * 4
    off_bytes = 3 if header == 12 + n * 3 else 4
    offs_arr = bytearray()
    cur = header
    for b in blocks:
        offs_arr += cur.to_bytes(off_bytes, 'little')
        cur += len(b)
    with open(path, 'wb') as f:
        f.write(struct.pack('<III', ABBREV_MAGIC_V3, n, off_bytes))
        f.write(offs_arr)
        for b in blocks:
            f.write(b)
    return cur


# --------------------------------------------------------------------------
# 回读（用于工具与迁移脚本，支持 v2/v3）
# --------------------------------------------------------------------------

def _u24(buf, off, width):
    v = buf[off] | (buf[off + 1] << 8) | (buf[off + 2] << 16)
    if width == 4:
        v |= buf[off + 3] << 24
    return v


def read_keys(path):
    """返回按字典序的 key 字节串列表。支持 IKEY v3/v1 与无 magic 旧格式。"""
    d = open(path, 'rb').read()
    magic, = struct.unpack_from('<I', d, 0)
    if magic == KEYS_MAGIC and len(d) >= 24:
        version = struct.unpack_from('<I', d, 4)[0]
        if version == KEYS_VERSION_V3:
            _, _, n, cap, bsz, nblocks = struct.unpack_from('<6I', d, 0)
            blob_start = 24 + cap * 4 + nblocks * 4
            boffs = struct.unpack_from('<%dI' % nblocks, d, 24 + cap * 4)
            keys = []
            for b in range(nblocks):
                p = blob_start + boffs[b]
                end = min(n, (b + 1) * bsz)
                cur = bytearray()
                for i in range(b * bsz, end):
                    pl, sl = d[p], d[p + 1]
                    p += 2
                    if pl > len(cur):
                        raise ValueError('keys.bin v3 前缀长度越界')
                    del cur[pl:]
                    cur += d[p:p + sl]
                    p += sl + 4
                    keys.append(bytes(cur))
            return keys
    if magic == KEYS_MAGIC:
        # 旧 IKEY v1: [magic][version=1][cap(2 的幂)][n] + slots + offsets + blob
        _, ver, cap, n = struct.unpack_from('<4I', d, 0)
        if ver != KEYS_VERSION_LEGACY:
            raise ValueError('未知 keys.bin 版本: %r' % (ver,))
        blob_start = 16 + cap * 4 + n * 4
        offsets = struct.unpack_from('<%dI' % n, d, 16 + cap * 4)
        keys = []
        for off in offsets:
            p = blob_start + off
            ln, = struct.unpack_from('<H', d, p)
            keys.append(d[p + 2:p + 2 + ln])
        return keys
    # 无 magic 旧格式: [count][offsets[count]][blob]
    n, = struct.unpack_from('<I', d, 0)
    blob_start = 4 + n * 4
    offsets = struct.unpack_from('<%dI' % n, d, 4)
    keys = []
    for off in offsets:
        p = blob_start + off
        ln, = struct.unpack_from('<H', d, p)
        keys.append(d[p + 2:p + 2 + ln])
    return keys


def read_candidates(path, keys_path=None):
    """返回 (pys, block_words)：pys 为按字典序的拼音列表，
    block_words[i] 为第 i 个拼音候选块里按文件顺序的候选词(bytes)列表。"""
    d = open(path, 'rb').read()
    magic, = struct.unpack_from('<I', d, 0)
    if keys_path is None:
        keys_path = os.path.join(os.path.dirname(path), 'keys.bin')
    if magic == CAND_MAGIC_V3:
        _, count, off_bytes = struct.unpack_from('<3I', d, 0)
        pys = read_keys(keys_path)
        if len(pys) != count:
            raise ValueError('candidates 键数 %d 与 keys.bin %d 不一致' % (count, len(pys)))
        blocks = []
        for i in range(count):
            off = _u24(d, 12 + i * off_bytes, off_bytes)
            p = off
            n = d[p]
            p += 1
            if n == 255:
                n, = struct.unpack_from('<I', d, p)
                p += 4
            ws = []
            for _ in range(n):
                ln = d[p]
                p += 1
                if ln == 255:
                    ln, = struct.unpack_from('<I', d, p)
                    p += 4
                ws.append(d[p:p + ln])
                p += ln + 2
            blocks.append(ws)
        return [p.decode() for p in pys], blocks
    if magic == CAND_MAGIC_V2:
        _, count = struct.unpack_from('<2I', d, 0)
        pys = read_keys(keys_path)
        offs = struct.unpack_from('<%dI' % count, d, 8)
        blocks = []
        for i in range(count):
            p = offs[i]
            n, = struct.unpack_from('<I', d, p)
            p += 4
            ws = []
            for _ in range(n):
                ln, = struct.unpack_from('<H', d, p)
                p += 2
                ws.append(d[p:p + ln])
                p += ln + 4
            blocks.append(ws)
        return [p.decode() for p in pys], blocks
    raise ValueError('未知 candidates magic: %08x' % magic)


def read_abbrev_groups(path, keys=None, blocks=None):
    """读 abbrev.bin（ABB1/ABB2/ABB3）成 {key: [(word, weight, py), ...]}。
    ABB3 需要提供 keys(py 列表) 与 blocks(候选词列表)。"""
    d = open(path, 'rb').read()
    magic, count = struct.unpack_from('<II', d, 0)
    groups = {}
    if magic == ABBREV_MAGIC_V3:
        if keys is None or blocks is None:
            keys, blocks = load_ref_maps(
                os.path.join(os.path.dirname(path), 'candidates.bin'),
                os.path.join(os.path.dirname(path), 'keys.bin'))
        off_bytes = struct.unpack_from('<I', d, 8)[0]
        for i in range(count):
            p = _u24(d, 12 + i * off_bytes, off_bytes)
            kl = d[p]
            p += 1
            key = d[p:p + kl].decode()
            p += kl
            n = d[p]
            p += 1
            if n == 255:
                n, = struct.unpack_from('<I', d, p)
                p += 4
            arr = []
            for _ in range(n):
                ref, wq = struct.unpack_from('<IH', d, p)
                p += 6
                ki = ref >> REF_KEY_SHIFT
                ordi = ref & REF_ORD_MASK
                w = blocks[ki][ordi]
                if not isinstance(w, str):
                    w = w.decode('utf-8')
                py = keys[ki]
                if not isinstance(py, str):
                    py = py.decode('utf-8')
                arr.append((w, wq / WEIGHT_SCALE, py))
            groups[key] = arr
        return groups
    if magic not in (ABBREV_MAGIC_V1, ABBREV_MAGIC_V2):
        raise ValueError('不是 abbrev.bin: %s' % path)
    has_py = (magic == ABBREV_MAGIC_V2)
    offs = struct.unpack_from('<%dI' % count, d, 8)
    for off in offs:
        p = off
        klen, = struct.unpack_from('<H', d, p)
        p += 2
        key = d[p:p + klen].decode()
        p += klen
        cnt, = struct.unpack_from('<I', d, p)
        p += 4
        arr = []
        for _ in range(cnt):
            wl, = struct.unpack_from('<H', d, p)
            p += 2
            word = d[p:p + wl].decode()
            p += wl
            wt, = struct.unpack_from('<f', d, p)
            p += 4
            py = ''
            if has_py:
                pl, = struct.unpack_from('<H', d, p)
                p += 2
                py = d[p:p + pl].decode()
                p += pl
            arr.append((word, wt, py))
        groups[key] = arr
    return groups


def load_ref_maps(cand_path, keys_path):
    """读 candidates.bin（v2/v3）+ keys.bin：返回
    (keys[list[str]] 按 keyidx，blocks_words[list[list[str]]] 按候选块序号)。"""
    pys, blocks_b = read_candidates(cand_path, keys_path)
    blocks = [[w.decode('utf-8') for w in ws] for ws in blocks_b]
    return list(pys), blocks

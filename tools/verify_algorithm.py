# -*- coding: utf-8 -*-
"""
用 Python 复刻 C++ 核心算法做逻辑验证（不需要编译器）：
1. DAWG 最小化：合并相同后缀子树
2. 前缀查询 / 精确查询 / 模糊查询（Levenshtein 自动机）
3. 用户词频覆盖排序
"""
import re
from collections import defaultdict

# ---------- 1. 构建 trie 并最小化成 DAWG ----------

class Node:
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
    """返回 (states, arcs, start)，states[i] = (value, [(label, target)])"""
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

# ---------- 2. 查询 ----------

def exact(states, start, key):
    cur = start
    for ch in key.encode('utf-8'):
        found = None
        for label, target in states[cur][1]:
            if label == ch:
                found = target
                break
        if found is None:
            return 0
        cur = found
    return states[cur][0]

def prefix(states, start, key):
    """走到输入串终点，再 DFS 收集自身及所有后代的终止态"""
    cur = start
    for ch in key.encode('utf-8'):
        found = None
        for label, target in states[cur][1]:
            if label == ch:
                found = target
                break
        if found is None:
            return []
        cur = found
    out = []
    seen = set()
    stack = [cur]
    while stack:
        node = stack.pop()
        if node in seen:
            continue
        seen.add(node)
        if states[node][0]:
            out.append(states[node][0])
        for _, target in states[node][1]:
            stack.append(target)
    return out

def fuzzy(states, start, key, max_edit):
    m = len(key)
    init = list(range(m + 1))
    stack = [(start, init)]
    seen = {(start, tuple(init))}
    out = []
    while stack:
        node, dp = stack.pop()
        if states[node][0] and dp[m] <= max_edit:
            out.append((states[node][0], dp[m]))
        for label, target in states[node][1]:
            ndp = [dp[0] + 1]
            for j in range(1, m + 1):
                sub = dp[j-1] + (0 if key[j-1].encode('utf-8')[0] == label else 1)
                dele = dp[j] + 1
                ins = ndp[j-1] + 1
                ndp.append(min(sub, dele, ins))
            if min(ndp) > max_edit:
                continue
            k = (target, tuple(ndp))
            if k not in seen:
                seen.add(k)
                stack.append((target, ndp))
    return out

# ---------- 3. 测试 ----------

def main():
    # 拼音 -> 候选块编号（模拟候选表偏移）
    entries = [
        ("zhong", 1), ("zhongwen", 2), ("zhongguo", 3),
        ("wen", 4), ("wenzi", 5), ("zi", 6),
        ("xie", 7), ("xiexie", 8),
        ("nihao", 9), ("ni", 10),
    ]
    root = build_trie(entries)
    states, start = minimize(root)

    # 统计：trie 节点数 vs DAWG 状态数，验证压缩效果
    def count_nodes(n):
        return 1 + sum(count_nodes(c) for c in n.arcs.values())
    trie_nodes = count_nodes(root)

    print(f"trie 节点数: {trie_nodes}")
    print(f"DAWG 状态数: {len(states)}")
    print(f"压缩率: {100*(1-len(states)/trie_nodes):.1f}%\n")

    assert exact(states, start, "zhong") == 1
    assert exact(states, start, "zhongwen") == 2
    assert exact(states, start, "zhongwenx") == 0
    print("[OK] 精确查询")

    p = prefix(states, start, "zhong")
    assert set(p) == {1, 2, 3}, p
    print(f"[OK] 前缀查询 zhong -> {p}")

    f = fuzzy(states, start, "zhog", 1)
    assert any(v == 1 for v, d in f), f
    print(f"[OK] 模糊查询 zhog(d=1) -> {f}")

    f2 = fuzzy(states, start, "zhongwe", 1)
    assert any(v == 2 for v, d in f2), f2
    print(f"[OK] 模糊查询 zhongwe(d=1) -> {f2}")

    # 用户词频覆盖
    merged = {"中": (100.0, 0), "种": (80.0, 0), "重": (70.0, 0)}
    import math
    user_count = 3
    merged["种"] = (100000.0 + math.log(1 + user_count), 1)
    ranked = sorted(merged.items(), key=lambda x: -x[1][0])
    assert ranked[0][0] == "种" and ranked[0][1][1] == 1
    print(f"[OK] 用户词频覆盖: {ranked}")

    print("\n全部算法验证通过。")

if __name__ == "__main__":
    main()

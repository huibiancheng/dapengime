#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
从词库挖"字级 bigram"，给整句组句做冷启动上下文。

思路：不用外部语料也能拿到搭配统计——词库里每个多字词本身就是一次
"这些字连用"的证据。"这时候/这时"给 (这,时) 投一票，"这是/你这是/
因为这是/这是秘密"给 (这,是) 投四票，于是"这"后面该接"是"就有了依据。

覆盖范围恰好对上最需要的地方：句首和虚词处的单字歧义（这是/这时、
几点/机电、请帮/青帮），这些位置左右都是单字，字对就是词对。

输出 bigram_seed.txt，格式与用户 bigram 相同：字<TAB>字<TAB>次数。

用法：
    python tools/build_bigram.py data/lexicon.txt data/bigram_seed.txt
"""

import io
import sys
from collections import Counter


def main():
    if len(sys.argv) < 3:
        sys.stderr.write(
            "用法: build_bigram.py <lexicon.txt> <bigram_seed.txt> [最少次数]\n")
        return 1
    src, dst = sys.argv[1], sys.argv[2]
    min_count = int(sys.argv[3]) if len(sys.argv) > 3 else 2

    pair = Counter()
    words = 0
    with io.open(src, encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 2:
                continue
            word = parts[1]
            if len(word) < 2:
                continue          # 单字不产生字对
            words += 1
            for i in range(len(word) - 1):
                a, b = word[i], word[i + 1]
                if a == b:
                    continue      # "看看/人人" 这类叠字没有消歧价值
                pair[(a, b)] += 1

    items = [(k, v) for k, v in pair.items() if v >= min_count]
    items.sort(key=lambda kv: (-kv[1], kv[0]))

    with io.open(dst, "w", encoding="utf-8", newline="\n") as out:
        for (a, b), c in items:
            out.write(u"%s\t%s\t%d\n" % (a, b, c))

    sys.stdout.write(
        "词条 %d，字对 %d，输出 %d 条（次数 >= %d）\n"
        % (words, len(pair), len(items), min_count))
    return 0


if __name__ == "__main__":
    sys.exit(main())

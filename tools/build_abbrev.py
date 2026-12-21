# -*- coding: utf-8 -*-
"""
构建简拼索引 abbrev.bin —— 只打声母也能出词（nh → 你好）

原理：
  lexicon.txt 的 key 是「按音节连写」的完整拼音（nihao），只要把它切成音节
  （最长匹配 + 回溯，音节表取自 core/include/ime_syllables.h），每个音节取首字母
  就得到简拼键 nh。同一个词可能有多个拼音变体（重 有 chong/zhong 两读），
  会生成多个简拼键，全部保留。

产物 abbrev.bin v3（magic 'ABB3'，小端，可 mmap，格式见 tools/dictfmt.py）：
  [u32 magic][u32 count][u32 off_bytes]
  [offsets: count x off_bytes]  ← 按 key 字典序，指向块
  块: [u8 keylen][key][u8 n]
      n x { [u32 ref], [u16 weight=round(w*32)] }
      ref = (拼音 key 下标 << 8) | 该词在候选表对应拼音块内的序号

每个候选仍然"带"完整连写拼音（py），是为了混拼（fenghl → 风火轮）：
混拼输入先转成简拼键（前缀音节取首字母 + 剩余声母 → fhl），
再查这个索引，最后用 py 校验"前缀确实以全拼形式出现、且音节边界对齐"。
v3 不再逐条重复存 word / py / f32 权重（那三项占 18MB 里的 15MB），
而是回指 candidates.bin + keys.bin（构建时按同一套词库排序算序号，
读端按 ref 取词和拼音），整文件从 18.1MB 降到约 4.6MB。

旧布局 v1（magic 'ABBR'）与 v2（magic 'ABB2'）读取端仍兼容。

用法:
  python tools/build_abbrev.py data/lexicon.txt data/abbrev.bin
"""
import math
import os
import re
import sys
from collections import defaultdict

import dictfmt

MAX_PER_KEY = 64          # 每键候选上限：2 字母键歧义极大，全留没意义
MIN_WORD_LEN = 2          # 单字不做简拼（一个字母要打什么？）
MAX_WORD_LEN = 6          # 超过 6 字的长词由 extend_abbrev.py 追加，避免重排旧权重

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def load_syllables():
    """从 C 头文件里读音节表，保证和运行期引擎用同一份"""
    path = os.path.join(ROOT, 'core', 'include', 'ime_syllables.h')
    with open(path, encoding='utf-8') as f:
        text = f.read()
    body = text[text.index('kImeSyllables[]'):]
    return sorted(set(re.findall(r'"([a-z]+)"', body)), key=len, reverse=True)


def split_key(py, by_len, want):
    """切成 want 个音节（want = 汉字数），切不出正好 want 个就返回 None。

    xian 这类串既可能是 xi+an 也可能是 xian，所以不能只贪心最长：
    带"还得剩几个音节"的预算回溯，既能剪枝又能保证音节数与字数一致。
    """
    n = len(py)

    def rec(pos, left):
        if pos == n:
            return [] if left == 0 else None
        if left <= 0:
            return None
        for s in by_len:
            if py.startswith(s, pos):
                r = rec(pos + len(s), left - 1)
                if r is not None:
                    return [s] + r
        return None

    return rec(0, want)


def is_cjk(ch):
    return '\u4e00' <= ch <= '\u9fff'


def load_essay(path):
    """读 rime-essay 的真实词频（繁体，转简体后取最大值）。

    为什么简拼要单独用这份词频：lexicon.txt 里有两类权重——essay/THUOCL 的
    真实词频，和 large_pinyin 兜底词条的「在复合词里出现的累计权重」。
    两者都落在 300~600 区间，混在一起排序就没有分辨率了：年会（兜底代理，
    452）会压过 你好（真实词频 21493，433），打 nh 首个候选变成「年会」。
    简拼只有 2~4 个字母，首屏头一两个位置几乎决定好不好用，所以这里
    把真实词频提到前面，兜底代理权重打 0.7 折放到后面。
    """
    if not path or not os.path.exists(path):
        return {}
    try:
        import zhconv
    except ImportError:
        print('提示: 未安装 zhconv，essay 词频无法转简体，改用 lexicon 权重')
        return {}
    table = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            parts = line.rstrip('\n').split('\t')
            if len(parts) < 2:
                continue
            word, cnt = parts[0].strip(), parts[1].strip()
            if not word:
                continue
            if not all(is_cjk(c) for c in word):
                continue
            try:
                n = int(float(cnt))
            except ValueError:
                continue
            w = zhconv.convert(word, 'zh-cn')
            if len(w) != len(word):
                continue
            if n > table.get(w, 0):
                table[w] = n
    return table


def main():
    if len(sys.argv) < 3:
        print('用法: python tools/build_abbrev.py <lexicon.txt> <abbrev.bin>')
        return 1
    lex_path, out_path = sys.argv[1], sys.argv[2]
    by_len = load_syllables()
    print(f'音节表: {len(by_len)} 个')

    essay_path = sys.argv[3] if len(sys.argv) > 3 else os.path.join(
        os.path.dirname(os.path.abspath(lex_path)), 'essay.txt')
    essay = load_essay(essay_path)
    if essay:
        print(f'真实词频: {essay_path} ({len(essay)} 条)')

    def score(word, lex_weight):
        """简拼排序分 = 0.6 x 词库权重 + 0.4 x 真实词频

        两边都有偏差，所以按比例混：词库权重里含「复合词累计」这类代理信号，
        单看它 年会 > 你好、损害 > 时候；只看真实词频又会被「这个/比较/你会」
        这类高频虚词组合霸榜，把 中国/北京 挤到第二。实测 0.4 权重下
        nh→你好、zg→中国、bj→北京、sh→时候 全部落到第一位。
        没有真实词频的词条（兜底入库的）打 0.7 折，排在有词频的词后面。
        """
        if word in essay:
            return lex_weight * 0.6 + math.log10(essay[word] + 1) * 100.0 * 0.4
        return lex_weight * 0.7

    groups = defaultdict(dict)   # abbrev -> {word: (weight, py)}
    py_groups = defaultdict(list)  # 与 build_dict_v2.py 相同的候选表分组（算 ref 用）
    total = 0
    used = 0
    bad_split = 0
    for line in open(lex_path, encoding='utf-8'):
        if not line or line.startswith('#'):
            continue
        parts = line.rstrip('\n').split('\t')
        if len(parts) < 2:
            continue
        py, word = parts[0], parts[1]
        # --- 候选表映射：与 build_dict_v2.py 完全相同的读法与默认值 ---
        try:
            freq = float(parts[2]) if len(parts) > 2 else 1.0
        except ValueError:
            freq = 1.0
        if freq <= 0:
            freq = 1.0
        py_groups[py].append((word, freq))
        # --- 简拼候选 ---
        if len(parts) < 3:
            continue
        total += 1
        if not (MIN_WORD_LEN <= len(word) <= MAX_WORD_LEN):
            continue
        if not all(is_cjk(c) for c in word):
            continue
        syls = split_key(py, by_len, len(word))
        if not syls:
            bad_split += 1
            continue
        key = ''.join(s[0] for s in syls)
        if len(key) < 2:
            continue
        try:
            w = float(parts[2])
        except ValueError:
            w = 1.0
        w = score(word, w)
        used += 1
        slot = groups[key]
        old = slot.get(word)
        if old is None or w > old[0]:
            slot[word] = (w, py)

    sorted_pys = sorted(py_groups)
    key_index = {py: i for i, py in enumerate(sorted_pys)}
    block_words = []
    for py in sorted_pys:
        es = sorted(py_groups[py], key=lambda e: (-e[1], e[0]))
        block_words.append([w for w, _ in es])

    kept = 0
    out_groups = {}
    for key in groups:
        items = sorted(groups[key].items(), key=lambda kv: (-kv[1][0], kv[0]))[:MAX_PER_KEY]
        kept += len(items)
        out_groups[key] = [(word, w, py) for word, (w, py) in items]

    dictfmt.write_abbrev_v3(out_path, out_groups, key_index, block_words)
    n = len(out_groups)

    size = os.path.getsize(out_path)
    print(f'词条: {total}, 参与简拼: {used}, 切分失败: {bad_split}')
    print(f'简拼键: {n}, 收录候选: {kept}, 文件: {size} 字节 ({size/1048576:.1f} MB)')
    for k in ('nh', 'zg', 'bj', 'sh', 'wm'):
        if k in groups:
            top = sorted(groups[k].items(), key=lambda kv: -kv[1][0])[:8]
            print(f'  {k:<4} ' + ' '.join(w for w, _ in top))
    return 0


if __name__ == '__main__':
    sys.exit(main())

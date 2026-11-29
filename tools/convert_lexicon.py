# -*- coding: utf-8 -*-
"""
把开源词库转换为统一词典格式: 拼音<TAB>词<TAB>词频

数据源（按优先级）:
  1. THUOCL-pinyin output/*.csv  词级拼音 + DF 词频 (15.5 万条, 拼音准确)
  2. mozillazg/phrase-pinyin-data pinyin.txt  词级拼音 (无词频)
  3. rime/rime-essay essay.txt  词 + 权重 (44 万条)
  4. mozillazg/pinyin-data kMandarin_8105.txt  单字拼音兜底

用法:
  python tools/convert_lexicon.py data <输出 lexicon.txt> [--no-rime]
"""
import csv
import glob
import math
import os
import sys
import unicodedata
from collections import defaultdict

TONE_MAP = str.maketrans(
    'āáǎàēéěèīíǐìōóǒòūúǔùǖǘǚǜ',
    'aaaaeeeeiiiioooouuuuvvvv'
)


def strip_tone(s):
    """去声调符号, ü->v"""
    return s.translate(TONE_MAP).lower()


def load_char_pinyin(path):
    """单字 -> 无声调拼音 (取第一个读音)"""
    table = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.strip()
            if line.startswith('#') or 'U+' not in line:
                continue
            cp_part, rest = line.split(':', 1)
            py = rest.split('#')[0].strip().split()[0]
            py = strip_tone(py).split(',')[0]
            table[chr(int(cp_part.replace('U+', ''), 16))] = py
    return table


def load_phrase_pinyin(path):
    """词 -> 无声调拼音串, e.g. '中国' -> 'zhongguo'"""
    table = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#') or ':' not in line:
                continue
            word, py = line.split(':', 1)
            syllables = strip_tone(py.strip()).split()
            if syllables:
                table[word] = ''.join(syllables)
    return table


def is_simplified_only(word, char_py):
    """只保留能在简体 8105 表中找到的字（滤掉繁体词）"""
    return all(c in char_py for c in word)


def main():
    if len(sys.argv) < 3:
        print('用法: python tools/convert_lexicon.py <data目录> <输出txt> [--no-rime]')
        return 1

    data_dir, out_path = sys.argv[1:3]
    use_rime = '--no-rime' not in sys.argv

    # (拼音, 词) -> 权重  (权重已归一化, 用 log 压缩数量级)
    entries = {}

    def add(py, word, weight):
        if not py or not word or len(py) > 32:
            return
        # 清理 BOM 与首尾空白（部分 CSV 的词条内嵌 BOM）
        word = word.replace('\ufeff', '').strip()
        if not word:
            return
        key = (py, word)
        if key not in entries or weight > entries[key]:
            entries[key] = weight

    # 1. THUOCL: CSV 的 pinyin 列是无声调空格分隔, 词级准确
    thuocl_count = 0
    for csv_path in sorted(glob.glob(os.path.join(data_dir, 'thuocl', '*.csv'))):
        with open(csv_path, encoding='utf-8', newline='') as f:
            for row in csv.DictReader(f):
                word = row.get('simp_word', '').strip()
                py = row.get('pinyin', '').strip()
                if not word or not py:
                    continue
                # 词级拼音: "fa zhan" -> "fazhan"; 容错去掉非字母
                py_key = ''.join(c for c in py.replace(' ', '') if c.isalpha()).lower()
                try:
                    freq = int(row.get('freq', '1') or '1')
                except ValueError:
                    freq = 1
                if freq <= 0:
                    freq = 1
                # DF 值跨度极大(1 ~ 百万), 用 log 压缩: 1->0, 1e6->6
                weight = math.log10(freq + 1) * 100.0
                add(py_key, word, weight)
                thuocl_count += 1

    # 2/3. Rime: 词 + 权重, 用 phrases 表补拼音, 单字表兜底, 只保留纯简体词
    char_py = load_char_pinyin(os.path.join(data_dir, 'kMandarin_8105.txt'))
    # large_pinyin.txt 有 41 万词级拼音（含多音词正确读音，如 重庆=chongqing）
    phrase_py_path = os.path.join(data_dir, 'large_pinyin.txt')
    if not os.path.exists(phrase_py_path):
        phrase_py_path = os.path.join(data_dir, 'phrase_pinyin.txt')
    phrase_py = load_phrase_pinyin(phrase_py_path) if os.path.exists(phrase_py_path) else {}
    print(f'词级拼音表: {phrase_py_path} ({len(phrase_py)} 条)')

    # large_pinyin.txt 按频率降序排列，行号即频率排名。
    # 用排名给兜底词赋频率信号：开发(132603) > 开法(132900) > 慨发(149625)。
    phrase_rank = {}
    if os.path.exists(phrase_py_path):
        with open(phrase_py_path, encoding='utf-8') as f:
            for idx, line in enumerate(f):
                line = line.strip()
                if not line or line.startswith('#') or ':' not in line:
                    continue
                word = line.split(':', 1)[0]
                if word not in phrase_rank:
                    phrase_rank[word] = idx

    # 汉字常用度基线：统计每个字在词库词条里出现时的累计权重。
    # rime-essay 的单字频率不可靠（"页"频率为0，生僻字"倻"却有449），
    # 用"该字出现在多少高频词里"来修正单字权重，让常用字排在生僻字前。
    char_word_weight = defaultdict(float)
    for (py, wd), wt in entries.items():
        if len(wd) == 1:
            continue
        for ch in wd:
            if '\u4e00' <= ch <= '\u9fff':
                char_word_weight[ch] += wt

    rime_total = 0
    rime_phrase = 0
    rime_char = 0
    rime_skip = 0
    if use_rime:
        with open(os.path.join(data_dir, 'essay.txt'), encoding='utf-8') as f:
            for line in f:
                parts = line.rstrip('\n').split('\t')
                if len(parts) < 2:
                    continue
                word, w = parts[0].strip(), parts[1].strip()
                if not word:
                    continue
                rime_total += 1

                # 只保留纯简体词，避免繁体候选污染简体输入法
                if not is_simplified_only(word, char_py):
                    rime_skip += 1
                    continue

                # 优先词级拼音表
                py_key = phrase_py.get(word)
                if py_key:
                    rime_phrase += 1
                else:
                    # 单字兜底 (可能有多音字错误, 权重压低)
                    py_key = ''.join(char_py[c] for c in word)
                    rime_char += 1

                try:
                    freq = int(float(w))
                except ValueError:
                    freq = 1
                if freq <= 0:
                    freq = 1
                # Rime 权重通常 < 1000, 同样 log 压缩; 单字兜底的再乘 0.8 降低优先级
                weight = math.log10(freq + 1) * 100.0
                if not phrase_py.get(word):
                    weight *= 0.8
                # 单字：用"字在词内累计权重"修正 essay 不可靠的单字频率。
                # 累计权重越大字越常用（页=34989 vs 倻=516），做 log 压缩后
                # 作为单字权重下限，保证常用单字排在生僻字前面。
                if len(word) == 1:
                    cww = char_word_weight.get(word, 0.0)
                    if cww > 0:
                        baseline = math.log10(cww + 1) * 60.0
                        weight = max(weight, baseline)
                add(py_key, word, weight)

    # 2.5. large_pinyin 全量词级拼音兜底：很多常用词（如"开发"）不在 THUOCL/rime
    #      词频表里，但有准确的词级拼音。放在 rime 之后，只补缺、不覆盖已有词频。
    #      兜底权重按组成字的"词内累计权重"计算：常用字组成的词(开发=开+发)
    #      得高分，生僻字组成的词得低分。这样既不会让生僻词(vs 页)反超，
    #      也不会让"开发"被低频生僻词"楷法"压过。
    phrase_total = 0
    phrase_added = 0
    for word, py_key in phrase_py.items():
        if not py_key or not word:
            continue
        if not is_simplified_only(word, char_py):
            continue
        phrase_total += 1
        key = (py_key, word)
        if key not in entries:
            # 权重 = 词频排名信号 + 字频基线。
            # large_pinyin 按频率降序，排名越靠前越高频：
            #   开发(132603) > 开法(132900) > 慨发(149625)。
            # 排名信号: log10(总行数-排名+1)*40，覆盖 300~150 区间；
            # 字频基线: 常用字组成的词额外加权，避免生僻词反超。
            rank = phrase_rank.get(word, len(phrase_rank))
            rank_signal = math.log10(max(1, len(phrase_rank) - rank + 1)) * 40.0
            chars = [c for c in word if '\u4e00' <= c <= '\u9fff']
            if chars:
                avg_cww = sum(char_word_weight.get(c, 0.0) for c in chars) / len(chars)
                char_bonus = math.log10(avg_cww + 1) * 15.0 if avg_cww > 0 else 0.0
            else:
                char_bonus = 0.0
            weight = rank_signal + char_bonus
            add(py_key, word, weight)
            phrase_added += 1

    # 写出: 按拼音排序
    with open(out_path, 'w', encoding='utf-8') as f:
        f.write('# 拼音\t词\t权重\n')
        f.write('# 来源: THUOCL-pinyin (清华) + mozillazg/phrase-pinyin-data + rime-essay\n')
        for (py, word), weight in sorted(entries.items()):
            f.write(f'{py}\t{word}\t{weight:.2f}\n')

    py_keys = {k[0] for k in entries}
    print(f'THUOCL 读入: {thuocl_count} 条')
    print(f'large_pinyin 词级拼音纳入: {phrase_added} / {phrase_total} 条')
    if use_rime:
        print(f'Rime 读入: {rime_total} 条 (词级拼音 {rime_phrase}, 单字兜底 {rime_char}, 繁体跳过 {rime_skip})')
    print(f'合并去重后: {len(entries)} 条, {len(py_keys)} 个拼音键')
    print(f'写出: {out_path}')
    return 0


if __name__ == '__main__':
    sys.exit(main())

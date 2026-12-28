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
import itertools
import math
import os
import sys
import unicodedata
from collections import defaultdict

TONE_MAP = str.maketrans(
    'āáǎàēéěèīíǐìōóǒòūúǔùǖǘǚǜü',
    'aaaaeeeeiiiioooouuuuvvvvv'
)


def strip_tone(s):
    """去声调符号, ü->v

    注意 ü 单独出现（不带调，如 lüe / nüe）也要转：早期只映射了带调的
    ǖǘǚǜ，结果 1102 个含「略/虐」的词键留在字典里是 lüe/nüe，
    用户按 lve/nve 永远查不到。
    """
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


def load_polyphone(path):
    """字 -> [读音...]（按常用度降序），来自 build_polyphone.py 的词级对齐统计。

    kMandarin 每字只给一个读音，多音字在库里就只剩一半：
    弹只有 dan，用户打 tan 一个字都出不来。这张表补上其它读音。
    """
    table = {}
    if not os.path.exists(path):
        print(f'警告: 缺少 {path}，多音字将只有主读音；'
              f'先跑 python tools/build_polyphone.py data')
        return table
    with open(path, encoding='utf-8') as f:
        for line in f:
            if line.startswith('#') or not line.strip():
                continue
            parts = line.rstrip('\n').split('\t')
            if len(parts) < 3:
                continue
            pairs = []
            for i in range(1, len(parts) - 1, 2):
                try:
                    pairs.append((parts[i], int(parts[i + 1])))
                except ValueError:
                    continue
            if pairs:
                table[parts[0]] = pairs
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


def make_t2s():
    """返回繁→简转换函数。

    rime-essay 是繁体词频表（他們/現在/已經/覺得），简体写法一条都没有。
    旧代码直接丢弃所有繁体词，导致"因为/现在/已经/他们"这类高频虚词拿不到
    真实词频，只能落到 large_pinyin 兜底权重（60~80），被同音生僻词
    （淫威 275、易经 362）彻底压死。正确做法是转成简体后再统计。
    """
    try:
        import zhconv
    except ImportError:
        print('警告: 未安装 zhconv，essay.txt 的繁体词会被跳过；'
              '建议 `python -m pip install zhconv`')
        return None
    return lambda s: zhconv.convert(s, 'zh-cn')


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
    #    优先 data/thuocl/*.csv；老布局把 CSV 直接放在 data/ 下（不是每个
    #    发行包都建 thuocl 子目录）。两处都找不到时直接报错退出——
    #    静默 0 条会让重建悄悄丢掉 15.5 万 THUOCL 词，之前已经踩过一次。
    thuocl_csvs = sorted(glob.glob(os.path.join(data_dir, 'thuocl', '*.csv')))
    if not thuocl_csvs:
        thuocl_csvs = sorted(glob.glob(os.path.join(data_dir, '*.csv')))
    if not thuocl_csvs:
        print(f'错误: 在 {data_dir}/thuocl/ 和 {data_dir}/ 下都找不到 THUOCL CSV',
              file=sys.stderr)
        return 1
    # car.csv 只喂专业词库（build_pro_dicts.py），不进基础词库：它的 DF 来自
    # 汽车垂类语料，权重严重偏高——磨合 330→511 把 mihss 首位从「模糊搜索」
    # 顶成「磨合搜索」，前保 102→482 把 qianbao 首位从「钱包」顶成「前保」。
    thuocl_csvs = [p for p in thuocl_csvs if os.path.basename(p) != 'car.csv']
    print(f'THUOCL CSV: {len(thuocl_csvs)} 个（{os.path.dirname(thuocl_csvs[0])}）')
    thuocl_count = 0
    for csv_path in thuocl_csvs:
        with open(csv_path, encoding='utf-8-sig', newline='') as f:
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
    poly = load_polyphone(os.path.join(data_dir, 'polyphone.txt'))
    print(f'多音字表: {len(poly)} 个字')

    def readings_of(ch):
        """该字的全部读音，主读音在前（kMandarin 优先，其余按常用度）"""
        primary = char_py.get(ch)
        extra = [r for r, _ in poly.get(ch, ()) if r != primary]
        return ([primary] if primary else []) + extra

    def reading_mult(ch, reading):
        """非主读音的权重系数。

        按「这个读音在真实词里占多大比例」定：弹=dàn 417 / tán 159，
        tán 占 28%，属于真正常用读音，不该打折太多，否则打 tan 时
        弹会掉到第四页；而「说」读 yuè 只占 0.4%，就该老实排后面。
        """
        pairs = poly.get(ch)
        if not pairs:
            return 0.45
        total = sum(n for _, n in pairs)
        if total <= 0:
            return 0.45
        for r, n in pairs:
            if r == reading:
                return 1.0 if n / total >= 0.10 else 0.45
        return 0.45
    # large_pinyin.txt 有 41 万词级拼音（含多音词正确读音，如 重庆=chongqing）
    phrase_py_path = os.path.join(data_dir, 'large_pinyin.txt')
    if not os.path.exists(phrase_py_path):
        phrase_py_path = os.path.join(data_dir, 'phrase_pinyin.txt')
    phrase_py = load_phrase_pinyin(phrase_py_path) if os.path.exists(phrase_py_path) else {}
    print(f'词级拼音表: {phrase_py_path} ({len(phrase_py)} 条)')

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

    # THUOCL 词条多为复合词（"软件开发/安全问题"），单独词本身常常缺权重。
    # 统计二字子串在复合词里的累计权重，作为该二字词真实常用度的代理：
    #   问题（出现在"安全问题/问题分析/…"）远高于 文体（只出现在"文体局"）。
    # 注意：large_pinyin.txt 是按 Unicode 码点排序，不是频率排序，不能用行号当词频。
    word_in_compound = defaultdict(float)
    for (py, wd), wt in entries.items():
        for i in range(len(wd) - 1):
            sub = wd[i:i + 2]
            if all('\u4e00' <= ch <= '\u9fff' for ch in sub):
                word_in_compound[sub] += wt

    t2s = make_t2s()
    rime_total = 0
    rime_conv = 0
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

                # essay 是繁体词频表：先转简体再统计，而不是丢弃繁体词
                if t2s and not is_simplified_only(word, char_py):
                    conv = t2s(word)
                    if conv and conv != word:
                        word = conv
                        rime_conv += 1

                # 转完仍含非简体字（生僻异体）：跳过，避免污染简体候选
                if not is_simplified_only(word, char_py):
                    rime_skip += 1
                    continue

                # 优先词级拼音表
                py_key = phrase_py.get(word)
                extra_keys = []
                if py_key:
                    rime_phrase += 1
                else:
                    # 单字兜底：多音字要展开成所有读音组合，
                    # 否则「弹不出」只会进 danbuchu，用户打 tanbuchu 找不到。
                    # 主组合（各字取主读音）保留较高权重，其余按概率靠后。
                    opts = [readings_of(c) for c in word]
                    opts = [[r for r in o if r] or [''] for o in opts]
                    if len(word) == 1:
                        # 单字交给 2.6 处理：那里按读音比例定权重
                        py_key = opts[0][0] if opts and opts[0] else ''
                        combos = [py_key]
                    elif any(len(o) > 1 for o in opts):
                        combos = [''.join(c) for c in itertools.islice(
                            itertools.product(*opts), 8)]
                    else:
                        combos = [''.join(char_py.get(c, '') for c in word)]
                    py_key = combos[0]
                    extra_keys = [k for k in combos[1:] if k and k != py_key]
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
                for k in extra_keys:
                    add(k, word, weight * 0.62)

    # 2.5. large_pinyin 全量词级拼音兜底：很多常用词（如"开发/问题"）不在 THUOCL/rime
    #      词频表里，但有准确的词级拼音。放在 rime 之后，只补缺、不覆盖已有词频。
    #      该文件按 Unicode 码点排序（不是频率），行号不能当词频用。
    #      兜底权重 = 二字词在 THUOCL 复合词里的累计频率信号 + 字频基线。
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
            # 权重 = 复合词频率信号 + 字频基线。
            # 二字词用"在 THUOCL 复合词里出现的累计权重"当真实词频：
            #   问题 >> 文体，开发 >> 开法，避免生僻词靠 Unicode 排序冒充高频。
            # 字频基线只作次要修正，保证常用字组成的词不被生僻字反超。
            compound = word_in_compound.get(word, 0.0) if len(word) == 2 else 0.0
            # 系数取 100：让真实词频信号压过字频基线（~70~85），
            # 使"问题(110→440)"稳居"文体(70→282)"与"优文(0)"之前。
            compound_signal = math.log10(compound + 1) * 100.0
            chars = [c for c in word if '\u4e00' <= c <= '\u9fff']
            if chars:
                avg_cww = sum(char_word_weight.get(c, 0.0) for c in chars) / len(chars)
                char_bonus = math.log10(avg_cww + 1) * 15.0 if avg_cww > 0 else 0.0
            else:
                char_bonus = 0.0
            weight = compound_signal + char_bonus
            add(py_key, word, weight)
            phrase_added += 1

    # 2.6 单字多读音：给每个多音字补上主读音以外的读音条目。
    #     只补"库里已经有单字条目"的字（8017 个字），避免生僻字凭空进候选。
    #     权重打个折：同音字里主读音仍然优先，但不至于打另一方拼音时找不到。
    single_extra = 0
    for (py, word), weight in list(entries.items()):
        if len(word) != 1:
            continue
        for r in readings_of(word)[1:]:
            if (r, word) not in entries:
                add(r, word, weight * reading_mult(word, r))
                single_extra += 1

    # 2.7 声明式补充词表：data/lexicon_extra.txt（语料挖出的新词）
    #     与 data/lexicon_domain.txt（人工整理的领域词）。两者都是
    #     「拼音\t词\t权重」，在全部自动来源之后合并：同键取大权重，
    #     同词新读音直接新增（多音字），不会覆盖掉旧来源里更高的权重。
    extra_total = 0
    for extra_name in ('lexicon_extra.txt', 'lexicon_domain.txt'):
        extra_path = os.path.join(data_dir, extra_name)
        if not os.path.exists(extra_path):
            print(f'补充词表 {extra_name}: 不存在，跳过')
            continue
        added = updated = ignored = 0
        with open(extra_path, encoding='utf-8-sig') as f:
            for line in f:
                line = line.rstrip('\n').strip()
                if not line or line.startswith('#'):
                    continue
                parts = line.split('\t')
                if len(parts) < 3:
                    ignored += 1
                    continue
                py = parts[0].strip().lower()
                word = parts[1].replace('\ufeff', '').strip()
                try:
                    weight = float(parts[2])
                except ValueError:
                    ignored += 1
                    continue
                if (not py or not word or not py.isascii() or not py.isalpha()
                        or len(word) < 1):
                    ignored += 1
                    continue
                key = (py, word)
                if key in entries:
                    if weight > entries[key] + 1e-9:
                        entries[key] = weight
                        updated += 1
                else:
                    entries[key] = weight
                    added += 1
        extra_total += added
        print(f'补充词表 {extra_name}: 新增 {added}，提权 {updated}，忽略 {ignored}')

    # 写出: 按拼音排序
    with open(out_path, 'w', encoding='utf-8') as f:
        f.write('# 拼音\t词\t权重\n')
        f.write('# 来源: THUOCL-pinyin (清华) + mozillazg/phrase-pinyin-data + rime-essay\n')
        f.write('# 补充: data/lexicon_extra.txt + data/lexicon_domain.txt\n')
        for (py, word), weight in sorted(entries.items()):
            f.write(f'{py}\t{word}\t{weight:.2f}\n')

    py_keys = {k[0] for k in entries}
    print(f'THUOCL 读入: {thuocl_count} 条')
    print(f'补充词表新增: {extra_total} 条')
    print(f'large_pinyin 词级拼音纳入: {phrase_added} / {phrase_total} 条')
    if use_rime:
        print(f'Rime 读入: {rime_total} 条 (词级拼音 {rime_phrase}, 单字兜底 {rime_char}, 繁体跳过 {rime_skip})')
    print(f'单字补读音: {single_extra} 条')
    print(f'合并去重后: {len(entries)} 条, {len(py_keys)} 个拼音键')
    print(f'写出: {out_path}')
    return 0


if __name__ == '__main__':
    sys.exit(main())

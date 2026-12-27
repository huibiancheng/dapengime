# -*- coding: utf-8 -*-
"""
把 THUOCL 专业词库 CSV（带词级拼音）转换成引擎运行时格式 pro_<id>.txt。

输出每行：  拼音\t词\t权重
  - 拼音 = 无声调、无空格的全拼串联（"zi fu chuan" → "zifuchuan"），
    与 convert_lexicon.py 的 THUOCL 分支、用户词库键同一套规范化；
  - 权重 = 1.2 × 100 × log10(freq+1)，与 convert_lexicon.py 的
    THUOCL 权重公式（log10(freq+1)*100）同源，再乘 dicts.json 里
    pro 条目的 weight（1.2 领域加成）。core 的 ProDicts 直接用，
    不再二次缩放。

输入：data/<NAME>.csv（THUOCL-pinyin 的 simp_word,trad_word,freq,pinyin）
输出：build/pro_dicts/pro_<id>.txt + 更新 data/dicts.json 与
      apps/settings/assets/dicts.json 的 pro 条目（url/size/sha256，
      指向 Release dicts-pro-1）。

用法:
  python tools/build_pro_dicts.py            # 只构建 + 报告，不改清单
  python tools/build_pro_dicts.py --write-manifest   # 同时更新两份 dicts.json
  python tools/build_pro_dicts.py --release-tag dicts-pro-1
"""
import argparse
import csv
import hashlib
import json
import math
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, 'data')
OUT_DIR = os.path.join(ROOT, 'build', 'pro_dicts')
SETTINGS_ASSETS = os.path.join(ROOT, 'apps', 'settings', 'assets')

# 领域加成：dicts.json 里 pro 条目的 weight（候选分数的相对倍数）
PRO_WEIGHT = 1.2

# CSV 文件名 → 词库 id（与 dicts.json 的 pro 条目一一对应）
CSV_TO_ID = {
    'IT': 'it',
    'medical': 'medical',
    'law': 'law',
    'caijing': 'caijing',
    'car': 'car',
    'food': 'food',
    'chengyu': 'chengyu',
    'diming': 'diming',
    'lishimingren': 'lishimingren',
    'poem': 'poem',
    'animal': 'animal',
}

TONE_MAP = str.maketrans(
    'āáǎàēéěèīíǐìōóǒòūúǔùǖǘǚǜü',
    'aaaaeeeeiiiioooouuuuvvvvv'
)


def normalize_pinyin(py: str) -> str:
    """词级拼音 → 无声调无空格小写键（与 convert_lexicon.py 同款容错）"""
    py = py.translate(TONE_MAP).lower()
    return ''.join(c for c in py if c.isalpha())


def build_one(csv_path: str, pro_id: str):
    """返回 (行数, {pinyin: {word: weight}})；坏行跳过"""
    entries = {}
    rows = 0
    with open(csv_path, encoding='utf-8-sig', newline='') as f:
        for row in csv.DictReader(f):
            word = (row.get('simp_word') or '').replace('\ufeff', '').strip()
            py = (row.get('pinyin') or '').strip()
            freq_text = (row.get('freq') or '').strip()
            if not word or not py or not freq_text:
                continue
            py_key = normalize_pinyin(py)
            if not py_key:
                continue
            try:
                freq = float(freq_text)
            except ValueError:
                continue
            if not (freq >= 0) or not math.isfinite(freq):
                continue
            weight = round(PRO_WEIGHT * 100.0 * math.log10(freq + 1.0), 2)
            per = entries.setdefault(py_key, {})
            # 同键同词留大权重
            if word not in per or per[word] < weight:
                per[word] = weight
            rows += 1
    return rows, entries


def write_tsv(entries, out_path: str) -> int:
    """按 (拼音, 权重降序) 写出 TSV；返回词条总数"""
    total = 0
    with open(out_path, 'w', encoding='utf-8', newline='\n') as f:
        for py_key in sorted(entries):
            per = entries[py_key]
            for word, weight in sorted(
                    per.items(), key=lambda kv: (-kv[1], kv[0])):
                f.write('%s\t%s\t%s\n' % (py_key, word, weight))
                total += 1
    return total


def update_count_fields(entry: dict, total: int) -> None:
    """回写 word_count 与 description 里的条数。

    旧实现从不回写：diming 的清单写着 word_count=0 / 「0 条」，设置页显示空词库，
    实际文件有 44802 行。description 形如「清华 THUOCL 医学词库（18749 条，DF 词频）」。
    """
    entry['word_count'] = total
    desc = entry.get('description')
    if desc:
        entry['description'] = re.sub(r'（\d+ 条', f'（{total} 条', desc)


def sha256_of(path: str) -> str:
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--write-manifest', action='store_true',
                    help='同时更新 data/dicts.json 与 apps/settings/assets/dicts.json')
    ap.add_argument('--release-tag', default='dicts-pro-1')
    args = ap.parse_args()

    os.makedirs(OUT_DIR, exist_ok=True)
    manifest_path = os.path.join(DATA, 'dicts.json')
    with open(manifest_path, encoding='utf-8') as f:
        manifest = json.load(f)

    built = {}   # pro_id → (filename, size, sha256)
    print('== 构建专业词库 TSV ==')
    for csv_name, pro_id in sorted(CSV_TO_ID.items()):
        csv_path = os.path.join(DATA, csv_name + '.csv')
        if not os.path.exists(csv_path):
            print('  [跳过] %s：没有 %s（本地无拼音数据，清单标 available=false）'
                  % (pro_id, csv_name + '.csv'))
            continue
        rows, entries = build_one(csv_path, pro_id)
        filename = 'pro_%s.txt' % pro_id
        out_path = os.path.join(OUT_DIR, filename)
        total = write_tsv(entries, out_path)
        size = os.path.getsize(out_path)
        sha = sha256_of(out_path)
        built[pro_id] = (filename, size, sha, total)
        print('  [OK] %-14s %6d 行 → %-18s %8d 字节  sha256=%s…'
              % (pro_id, rows, filename, size, sha[:12]))

    if not built:
        print('没有构建出任何词库，退出', file=sys.stderr)
        return 1

    # 更新清单：pro 条目指向新 Release；本地没数据的标 available=false
    print('== 更新 dicts.json ==')
    base_url = ('https://github.com/huibiancheng/dapengime/releases/download/'
                + args.release_tag + '/')
    changed = 0
    for entry in manifest['dicts']:
        if entry.get('role') != 'pro':
            continue
        pro_id = entry['id']
        if pro_id in built:
            filename, size, sha, total = built[pro_id]
            entry['url'] = base_url + filename
            entry['size'] = size
            entry['sha256'] = sha
            entry['format'] = 'pro-tsv'
            entry['installed'] = False
            entry['available'] = True
            update_count_fields(entry, total)
            entry.pop('pending', None)
            changed += 1
            print('  [OK] %-14s → %s（%d 条）' % (pro_id, filename, total))
        else:
            entry['available'] = False
            entry['pending'] = '本地缺少带拼音的源数据，暂不可下载'
            print('  [--] %-14s 标记 available=false' % pro_id)

    if args.write_manifest:
        text = json.dumps(manifest, ensure_ascii=False, indent=2) + '\n'
        with open(manifest_path, 'w', encoding='utf-8') as f:
            f.write(text)
        print('  已写入 %s' % manifest_path)
        os.makedirs(SETTINGS_ASSETS, exist_ok=True)
        assets_path = os.path.join(SETTINGS_ASSETS, 'dicts.json')
        with open(assets_path, 'w', encoding='utf-8') as f:
            f.write(text)
        print('  已写入 %s（设置 app 内置清单）' % assets_path)
    else:
        print('  [dry-run] 加 --write-manifest 才落盘')

    print('\n== 发布提醒 ==')
    print('Release 资产（tag: %s）：' % args.release_tag)
    for pro_id, (filename, size, sha, total) in sorted(built.items()):
        print('  %s  %d 字节  %d 条  sha256=%s' % (filename, size, total, sha))
    return 0


if __name__ == '__main__':
    sys.exit(main())
#!/usr/bin/env bash
# 把核心词库复制到 iOS 扩展资源目录（该目录不入库，由本脚本生成）
#
# 用法：
#   ./prepare_data.sh              默认集：base.fst + keys.bin + candidates.bin + emoji.bin
#   ./prepare_data.sh --full       追加 abbrev.bin（简拼）、initial.bin 与整句搭配表
#
# iOS 键盘扩展的内存上限约 50~60 MB，数据越大越容易被系统回收。
# 默认集已去掉简拼索引，能明显降低驻留；需要简拼再开 --full 并自行观察真机表现。
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
DEST="$HERE/Resources/Data"

FILES=(base.fst keys.bin candidates.bin emoji.bin)
if [ "${1:-}" = "--full" ]; then
    FILES+=(abbrev.bin initial.bin bigram_seed.bin word_bigram.bin word_trigram.bin word_unigram.bin)
fi

for f in "${FILES[@]}"; do
    if [ ! -f "$ROOT/data/$f" ]; then
        echo "缺少 $ROOT/data/$f，请先在仓库根目录生成词典数据" >&2
        exit 1
    fi
done

rm -rf "$DEST"
mkdir -p "$DEST"
for f in "${FILES[@]}"; do
    cp "$ROOT/data/$f" "$DEST/"
done
touch "$DEST/.gitkeep"

echo "已复制 ${#FILES[@]} 个文件到 $DEST："
du -h "$DEST"/* | sed 's/^/  /'
echo "总计：$(du -sh "$DEST" | cut -f1)"

#!/usr/bin/env bash
# 在 macOS 上构建 DapengIME.app（需要 Xcode Command Line Tools）
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
APP="$HERE/build/DapengIME.app"

if ! command -v clang++ >/dev/null 2>&1; then
    echo "找不到 clang++，请先安装 Xcode Command Line Tools：xcode-select --install" >&2
    exit 1
fi
if [ ! -f "$ROOT/data/base.fst" ]; then
    echo "缺少 $ROOT/data/base.fst，请先在仓库根目录生成词典数据" >&2
    exit 1
fi

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/data"

echo "[1/3] 编译核心与 IMK 外壳..."
clang++ -std=c++17 -O2 -fobjc-arc \
    -I"$ROOT/core/include" \
    "$HERE/src/main.mm" \
    "$HERE/src/DapengInputController.mm" \
    "$ROOT/core/src/ime_core.cpp" \
    "$ROOT/core/src/ime_t9.cpp" \
    "$ROOT/core/src/ime_session.cpp" \
    "$ROOT/core/src/ime_fst.cpp" \
    "$ROOT/core/src/ime_emoji.cpp" "$ROOT/core/src/ime_english.cpp" "$ROOT/core/src/ime_pro.cpp" \
    "$ROOT/core/src/ime_user_trie.cpp" \
    "$ROOT/core/src/ime_config.cpp" \
    "$ROOT/core/src/ime_tables.cpp" \
    "$ROOT/core/src/ime_fuzzy.cpp" \
    "$ROOT/core/src/ime_sentence.cpp" \
    "$ROOT/core/src/ime_query.cpp" \
    "$ROOT/core/src/ime_query_t9.cpp" \
    -framework Cocoa \
    -framework InputMethodKit \
    -o "$APP/Contents/MacOS/DapengIME"

echo "[2/3] 写入 Info.plist 与词库..."
cp "$HERE/Resources/Info.plist" "$APP/Contents/Info.plist"
for f in base.fst keys.bin candidates.bin abbrev.bin initial.bin bigram_seed.bin word_bigram.bin word_trigram.bin word_unigram.bin emoji.bin; do
    cp "$ROOT/data/$f" "$APP/Contents/Resources/data/"
done

echo "[3/3] ad-hoc 签名..."
codesign --force --deep --sign - "$APP" >/dev/null 2>&1 || \
    echo "  ad-hoc 签名失败，本机自用可忽略（分发前需要开发者证书）"

echo "完成: $APP"
echo "下一步: ./install.sh"

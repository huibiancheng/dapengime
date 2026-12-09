#!/bin/sh
# 把 Android 语音模型打成一个可下载的语音包（zip + manifest 校验清单）。
#
# 用法：packaging/android/build-voice-pack.sh [输出目录]
#   默认输出到 packaging/android/dist/
#
# 产物：dapeng-voice-zh.zip、SHA256SUMS
#   上传到 GitHub Release（tag voice），App 首次长按空格时按需下载。
#   模型源文件在 platforms/android/voice/，由 tools/fetch_sherpa.sh 下载。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
SRC="$ROOT/platforms/android/voice"
OUT=${1:-$ROOT/packaging/android/dist}
NAME=dapeng-voice-zh.zip

FILES="encoder-epoch-99-avg-1.int8.onnx \
       decoder-epoch-99-avg-1.onnx \
       joiner-epoch-99-avg-1.int8.onnx \
       tokens.txt"

for f in $FILES; do
    if [ ! -f "$SRC/$f" ]; then
        echo "缺少模型文件：$SRC/$f" >&2
        echo "先运行 tools/fetch_sherpa.sh 下载" >&2
        exit 1
    fi
done

mkdir -p "$OUT"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT INT TERM

: > "$WORK/manifest.txt"
for f in $FILES; do
    cp "$SRC/$f" "$WORK/$f"
    sum=$(sha256sum "$SRC/$f" | cut -d' ' -f1)
    size=$(stat -c %s "$SRC/$f")
    printf '%s  %s  %s\n' "$sum" "$size" "$f" >> "$WORK/manifest.txt"
done

rm -f "$OUT/$NAME"
( cd "$WORK" && zip -9 -q "$OUT/$NAME" $FILES manifest.txt )

( cd "$OUT" && sha256sum "$NAME" > SHA256SUMS )

echo "语音包：$OUT/$NAME"
ls -l "$OUT/$NAME"
echo "校验和："
cat "$OUT/SHA256SUMS"
echo "内容："
unzip -l "$OUT/$NAME" | sed -n '1,12p'

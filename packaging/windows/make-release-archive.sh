#!/usr/bin/env bash
# 把 Windows 发布目录（platforms/windows/release/）打成压缩包。
# 用法：packaging/windows/make-release-archive.sh [发布目录] [输出目录]
#   默认发布目录 platforms/windows/release，输出 dist/
# 产物（版本号来自仓库根 VERSION）：
#   dist/dapeng-ime-windows-<VERSION>.zip      通用，Windows 双击即可解压（deflate）
#   dist/dapeng-ime-windows-<VERSION>.tar.xz   LZMA2 最高压缩，体积最小（需 7-Zip 等解压）
#   dist/dapeng-ime-windows-<VERSION>.sha256   校验和
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
VERSION="$(cat "$ROOT/VERSION" 2>/dev/null || echo 0.0.0-dev)"
SRC="${1:-$ROOT/platforms/windows/release}"
OUT="${2:-$ROOT/dist}"

if [ ! -d "$SRC" ] || [ -z "$(ls -A "$SRC" 2>/dev/null)" ]; then
    echo "[archive] 发布目录为空：$SRC（先运行 platforms/windows/build_ts.bat）" >&2
    exit 1
fi
for f in ime_setup.exe ime_tsf.dll base.fst keys.bin candidates.bin; do
    if [ ! -f "$SRC/$f" ]; then
        echo "[archive] 缺少发布文件：$SRC/$f" >&2
        exit 1
    fi
done

mkdir -p "$OUT"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT INT TERM
cp -a "$SRC/." "$WORK/"

NAME="dapeng-ime-windows-$VERSION"
ZIP="$OUT/$NAME.zip"
TXZ="$OUT/$NAME.tar.xz"
rm -f "$ZIP" "$TXZ"

# zip：通用格式，deflate 压缩
( cd "$WORK" && zip -9 -q -r "$ZIP" . )
# tar.xz：LZMA2 最高压缩，v3 词典（42 MB）可压到约 18 MB
( cd "$WORK" && tar -cf - . | xz -9e -T0 > "$TXZ" )

( cd "$OUT" && sha256sum "$NAME.zip" "$NAME.tar.xz" > "$NAME.sha256" )

echo "发布包："
ls -lh "$ZIP" "$TXZ"
echo "校验和："
cat "$OUT/$NAME.sha256"

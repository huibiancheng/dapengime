#!/usr/bin/env bash
# 下载 macOS 端侧神经重排依赖 onnxruntime（体积大，不进 git）：
#   platforms/macos/onnxruntime/include/onnxruntime/*.h
#   platforms/macos/onnxruntime/lib/libonnxruntime*.dylib
#
# 来源：GitHub Releases 的 onnxruntime-osx-arm64（Apple Silicon 官方构建，
# MIT 许可）。版本与 Linux deb / Windows / Android 对齐（1.32.0）。
# Intel Mac 官方无预编译包，请 brew install onnxruntime 后直接构建
# （platforms/macos/build.sh 会自动探测 Homebrew）。
#
# 用法：tools/fetch_onnxruntime_macos.sh
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
DST="$ROOT/platforms/macos/onnxruntime"
ORT_VER="${ORT_VER:-1.32.0}"
URL="${ORT_URL:-https://github.com/microsoft/onnxruntime/releases/download/v${ORT_VER}/onnxruntime-osx-arm64-${ORT_VER}.tgz}"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT INT TERM

echo "下载 onnxruntime-osx-arm64 ${ORT_VER} ..."
tgz="$TMP/ort.tgz"
if ! curl -fL --retry 3 --connect-timeout 20 -o "$tgz" "$URL"; then
    rm -f "$tgz"
    echo "下载失败：$URL" >&2
    exit 1
fi

echo "解包 include/ + lib/ ..."
mkdir -p "$TMP/x"
tar -xzf "$tgz" -C "$TMP/x" --strip-components=1
rm -rf "$DST"
mkdir -p "$DST"
cp -a "$TMP/x/include" "$DST/include"
mkdir -p "$DST/lib"
cp "$TMP/x/lib/"libonnxruntime*.dylib "$DST/lib/" 2>/dev/null || \
    cp -a "$TMP/x/lib/"* "$DST/lib/"

echo "完成: $DST"
echo "下一步: bash platforms/macos/build.sh"
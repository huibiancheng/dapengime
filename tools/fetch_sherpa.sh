#!/bin/sh
# 下载 Android 语音输入依赖（体积大，不进 git）：
#   platforms/android/app/libs/sherpa-onnx-2.0.3.aar
#   platforms/android/app/src/main/assets/sherpa/ 下的 int8 流式中文模型
#
# 默认走国内镜像，可用环境变量覆盖：
#   SHERPA_GH_MIRROR=https://gh-proxy.com/
#   SHERPA_HF_MIRROR=https://hf-mirror.com
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
AAR_DIR="$ROOT/platforms/android/app/libs"
MODEL_DIR="$ROOT/platforms/android/app/src/main/assets/sherpa"
GH="${SHERPA_GH_MIRROR-https://gh-proxy.com/}"
HF="${SHERPA_HF_MIRROR-https://hf-mirror.com}"
MODEL_REPO="$HF/csukuangfj/sherpa-onnx-streaming-zipformer-zh-14M-2023-02-23/resolve/main"
AAR_URL="https://github.com/k2-fsa/sherpa-onnx/releases/download/v2.0.3/sherpa-onnx-2.0.3.aar"

mkdir -p "$AAR_DIR" "$MODEL_DIR"

download() { # url 目标
    echo "下载 $1"
    part="$2.part"
    if ! curl -fL --retry 3 --connect-timeout 20 -o "$part" "$1"; then
        rm -f "$part"
        return 1
    fi
    mv "$part" "$2"
}

if [ -f "$AAR_DIR/sherpa-onnx-2.0.3.aar" ]; then
    echo "已存在 sherpa-onnx-2.0.3.aar"
else
    download "${GH}${AAR_URL}" "$AAR_DIR/sherpa-onnx-2.0.3.aar" \
        || download "$AAR_URL" "$AAR_DIR/sherpa-onnx-2.0.3.aar"
fi

for f in encoder-epoch-99-avg-1.int8.onnx \
         decoder-epoch-99-avg-1.onnx \
         joiner-epoch-99-avg-1.int8.onnx \
         tokens.txt; do
    if [ -f "$MODEL_DIR/$f" ]; then
        echo "已存在 $f"
    else
        download "$MODEL_REPO/$f" "$MODEL_DIR/$f"
    fi
done

ls -l "$AAR_DIR" "$MODEL_DIR"

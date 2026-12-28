#!/bin/sh
# 按 models/reranker-8m/required_operators_and_types.config 裁剪编译 Android arm64
# 的 libonnxruntime.so（ORT minimal build，只保留重排模型用到的算子与数据类型）。
#
# 体积：官方全量 AAR 的 so 34.63 MB（压缩后 13.10 MiB）→ 裁剪后 4.59 MB（压缩后约 2 MiB），
# 零质量损失（模型输出现有全量版逐位一致）。需要 ORT 源码 + Android NDK + cmake + ninja，
# 首次编译约 10 分钟；普通出包无需重跑，直接用已生成的 jniLibs so 即可。
#
# 用法：tools/build_onnxruntime_android_minimal.sh
#   ORT_SRC=/path/to/onnxruntime 可复用已解压的源码目录；否则自动下载 v1.32.0 tarball。
#   ANDROID_HOME / ANDROID_NDK_VERSION 可覆盖 SDK / NDK 路径。

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ORT_VER="${ORT_VER:-1.32.0}"
OPS_CONFIG="$ROOT/models/reranker-8m/required_operators_and_types.config"
JNI_DIR="$ROOT/platforms/android/app/src/main/jniLibs/arm64-v8a"
ANDROID_HOME="${ANDROID_HOME:-/home/peng/Android/Sdk}"
NDK_VER="${NDK_VER:-26.3.11579264}"
NDK_PATH="$ANDROID_HOME/ndk/$NDK_VER"
WORK="${ORT_WORK:-/tmp/ort-minimal-build}"

[ -f "$OPS_CONFIG" ] || { echo "缺少算子清单: $OPS_CONFIG" >&2; exit 1; }
[ -d "$NDK_PATH" ] || { echo "缺少 NDK: $NDK_PATH" >&2; exit 1; }
command -v cmake >/dev/null || { echo "缺少 cmake" >&2; exit 1; }
command -v ninja >/dev/null || { echo "缺少 ninja" >&2; exit 1; }
python3 -c "from onnxruntime.tools import *" 2>/dev/null || true

# reduce_op_kernels.py 需要 flatbuffers Python 模块
if ! python3 -c "import flatbuffers" 2>/dev/null; then
    echo "安装 flatbuffers Python 模块 ..."
    python3 -m pip install --quiet flatbuffers
fi

SRC="${ORT_SRC:-$WORK/onnxruntime}"
if [ ! -f "$SRC/build.sh" ]; then
    mkdir -p "$WORK"
    TAR="$WORK/onnxruntime-$ORT_VER.tar.gz"
    if [ ! -s "$TAR" ]; then
        echo "下载 onnxruntime v$ORT_VER 源码 ..."
        curl -fL --retry 3 --connect-timeout 20 -o "$TAR" \
            "https://codeload.github.com/microsoft/onnxruntime/tar.gz/refs/tags/v$ORT_VER"
    fi
    mkdir -p "$SRC"
    # tarball 解压时 utime 可能受沙箱限制而报 warning，文件本身完整
    tar -xzf "$TAR" -C "$SRC" --strip-components=1 --no-same-owner 2>/dev/null || true
fi
[ -f "$SRC/build.sh" ] || { echo "源码解压失败: $SRC" >&2; exit 1; }

echo "编译 minimal ORT（arm64-v8a, API 26, MinSizeRel）..."
python3 "$SRC/tools/ci_build/build.py" \
    --build_dir "$WORK/build/Android" \
    --config MinSizeRel \
    --build_shared_lib \
    --minimal_build \
    --disable_ml_ops \
    --include_ops_by_config "$OPS_CONFIG" \
    --enable_reduced_operator_type_support \
    --android \
    --android_sdk_path "$ANDROID_HOME" \
    --android_ndk_path "$NDK_PATH" \
    --android_api 26 \
    --android_abi arm64-v8a \
    --skip_tests \
    --skip_submodule_sync \
    --parallel 8

SO="$WORK/build/Android/MinSizeRel/libonnxruntime.so"
[ -s "$SO" ] || { echo "编译未产出 $SO" >&2; exit 1; }
nm -D "$SO" | grep -q 'OrtGetApiBase' || { echo "缺少 OrtGetApiBase 导出" >&2; exit 1; }

mkdir -p "$JNI_DIR"
cp "$SO" "$JNI_DIR/libonnxruntime.so"
echo "完成：$(ls -lh "$JNI_DIR/libonnxruntime.so")"
echo "如需回退全量版：tools/fetch_onnxruntime.sh"

#!/bin/sh
# 下载 Android 端侧神经重排依赖 onnxruntime（体积大，不进 git）：
#   platforms/android/app/src/main/jniLibs/arm64-v8a/libonnxruntime.so
#   platforms/android/app/src/main/cpp/onnxruntime/include/onnxruntime/*.h
#
# 来源：Maven Central 的 onnxruntime-android AAR（只取 native 部分，
# Java 绑定 libonnxruntime4j_jni.so 与 classes.jar 用不到，不解包）。
# 版本与 Linux deb 的运行库对齐（libonnxruntime1.32 → 1.32.0）。
#
# 默认走 Maven Central，可用环境变量覆盖为国内镜像：
#   ORT_MVN=https://maven.aliyun.com/repository/central
#
# 用法：tools/fetch_onnxruntime.sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
JNI_DIR="$ROOT/platforms/android/app/src/main/jniLibs/arm64-v8a"
INC_DIR="$ROOT/platforms/android/app/src/main/cpp/onnxruntime/include/onnxruntime"
ORT_VER="${ORT_VER:-1.32.0}"
MVN="${ORT_MVN-https://repo1.maven.org/maven2}"
AAR_URL="$MVN/com/microsoft/onnxruntime/onnxruntime-android/$ORT_VER/onnxruntime-android-$ORT_VER.aar"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT INT TERM

echo "下载 onnxruntime-android $ORT_VER AAR ..."
part="$TMP/aar.part"
if ! curl -fL --retry 3 --connect-timeout 20 -o "$part" "$AAR_URL"; then
    rm -f "$part"
    echo "下载失败：$AAR_URL" >&2
    echo "可尝试国内镜像：ORT_MVN=https://maven.aliyun.com/repository/central $0" >&2
    exit 1
fi
mv "$part" "$TMP/aar.aar"

echo "解包 native 部分 ..."
mkdir -p "$JNI_DIR" "$INC_DIR"
# 只解 arm64-v8a 的 C++ 运行库与 C++ 头文件
unzip -q -o "$TMP/aar.aar" \
    "jni/arm64-v8a/libonnxruntime.so" \
    "headers/*" \
    -d "$TMP/x"
cp "$TMP/x/jni/arm64-v8a/libonnxruntime.so" "$JNI_DIR/"
# AAR 的 headers/ 是平铺的；ime_rerank.cpp 用 <onnxruntime/onnxruntime_cxx_api.h>
# 引用，故统一放进 onnxruntime/ 子目录（头文件之间是同目录引号 include，不受影响）
cp "$TMP/x/headers/"*.h "$TMP/x/headers/"*.inc "$INC_DIR/" 2>/dev/null || true

echo "完成："
echo "  运行库: $JNI_DIR/libonnxruntime.so"
echo "  头文件: $INC_DIR/ ($(ls "$INC_DIR" | wc -l) 个)"
echo "构建 APK 前确保已运行本脚本（与 fetch_sherpa.sh 同为 gitignore 依赖）。"

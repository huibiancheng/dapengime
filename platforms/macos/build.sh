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

# --- 端侧神经重排（onnxruntime）：全平台编入，ort 是硬依赖 ---
# 头/库来源（按序探测）：仓库内 vendored 前缀 platforms/macos/onnxruntime
# （tools/fetch_onnxruntime_macos.sh 下载解包），或 Homebrew libonnxruntime。
ORT_INC=""
ORT_LIBS=""
ORT_COPY_SO=""
VENDOR="$HERE/onnxruntime"
if [ -f "$VENDOR/include/onnxruntime/onnxruntime_cxx_api.h" ]; then
    # vendored：头在 VENDOR/include，库找 VENDOR/lib 下的 dylib
    for so in "$VENDOR"/lib/libonnxruntime*.dylib; do
        if [ -f "$so" ]; then
            ORT_INC="-I$VENDOR/include"
            ORT_LIBS="-L$VENDOR/lib -l:$(basename "$so")"
            ORT_COPY_SO="$so"   # 随 app 分发（rpath @executable_path）
            break
        fi
    done
fi
if [ -z "$ORT_INC" ]; then
    # Homebrew 兜底（头 + dylib 都在 brew 前缀下）
    for brew in /opt/homebrew /usr/local; do
        if [ -f "$brew/include/onnxruntime/onnxruntime_cxx_api.h" ] && \
           ls "$brew"/lib/libonnxruntime*.dylib >/dev/null 2>&1; then
            ORT_INC="-I$brew/include"
            ORT_LIBS="-L$brew/lib -lonnxruntime"
            break
        fi
    done
fi
if [ -z "$ORT_INC" ] || [ -z "$ORT_LIBS" ]; then
    echo "错误: 未找到 onnxruntime（重排为硬依赖）。" >&2
    echo "  跑 tools/fetch_onnxruntime_macos.sh，或 brew install onnxruntime。" >&2
    exit 1
fi
echo "[build] 端侧神经重排（onnxruntime）: $ORT_INC | $ORT_LIBS"

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/data"

echo "[1/3] 编译核心与 IMK 外壳..."
clang++ -std=c++17 -O2 -fobjc-arc \
    -I"$ROOT/core/include" $ORT_INC \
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
    "$ROOT/core/src/ime_rerank.cpp" \
    $ORT_LIBS \
    -framework Cocoa \
    -framework InputMethodKit \
    -o "$APP/Contents/MacOS/DapengIME"

# vendored onnxruntime 随 app 分发：拷到可执行文件旁 + rpath 兜底
if [ -n "$ORT_COPY_SO" ]; then
    cp "$ORT_COPY_SO" "$APP/Contents/MacOS/"
    install_name_tool -add_rpath @executable_path "$APP/Contents/MacOS/DapengIME" 2>/dev/null || true
fi

echo "[2/3] 写入 Info.plist 与词库..."
cp "$HERE/Resources/Info.plist" "$APP/Contents/Info.plist"
for f in base.fst keys.bin candidates.bin abbrev.bin initial.bin bigram_seed.bin word_bigram.bin word_trigram.bin word_unigram.bin emoji.bin; do
    cp "$ROOT/data/$f" "$APP/Contents/Resources/data/"
done
# 神经重排模型（引擎按 <词库目录>/reranker 加载；缺失运行时静默降级）
if [ -f "$ROOT/models/reranker-8m/lm_step.ort" ]; then
    mkdir -p "$APP/Contents/Resources/data/reranker"
    cp "$ROOT/models/reranker-8m/lm_step.ort" \
       "$ROOT/models/reranker-8m/model.json" \
       "$ROOT/models/reranker-8m/vocab.json" \
       "$APP/Contents/Resources/data/reranker/"
fi

echo "[3/3] ad-hoc 签名..."
codesign --force --deep --sign - "$APP" >/dev/null 2>&1 || \
    echo "  ad-hoc 签名失败，本机自用可忽略（分发前需要开发者证书）"

echo "完成: $APP"
echo "下一步: ./install.sh"

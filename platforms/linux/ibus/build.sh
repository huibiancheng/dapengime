#!/usr/bin/env bash
# 构建/安装大鹏拼音 IBus 引擎
#   ./build.sh            仅编译到 build/ibus-engine-dapeng
#   ./build.sh install    编译并安装到 ~/.local（无需 root）
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
CORE="$ROOT/core"
BUILD="$HERE/build"

CXX="${CXX:-g++}"
DEV="${DAPENGIME_IBUS_DEV:-/tmp/ibus-dev/usr}"
ORT_DEV="${DAPENGIME_ORT_DEV:-/tmp/ort-dev/usr}"
VERSION="${DAPENGIME_VERSION:-$(cat "$ROOT/VERSION" 2>/dev/null || echo 0.0.0-dev)}"

# 精简构建：DAPENGIME_LITE=1 时不编入神经重排（不需要 onnxruntime），
# 也不加载词级 ngram 表；源码不变，靠 core/include/ime_build.h 的条件编译。
LITE="${DAPENGIME_LITE:-0}"
if [ "$LITE" = 1 ]; then
    BUILD_DEFS="-DDAPENGIME_LITE=1"
else
    BUILD_DEFS=""
fi

mkdir -p "$BUILD"

if pkg-config --exists ibus-1.0 2>/dev/null; then
    echo "[build] 使用 pkg-config 查找 ibus-1.0"
    CFLAGS_STR="$(pkg-config --cflags ibus-1.0)"
    LIBS_STR="$(pkg-config --libs ibus-1.0)"
elif [ -f "$DEV/include/ibus-1.0/ibus.h" ]; then
    echo "[build] 使用本地开发头文件: $DEV"
    CFLAGS_STR="-I$DEV/include/ibus-1.0 -I$DEV/include/glib-2.0 -I$DEV/lib/x86_64-linux-gnu/glib-2.0/include"
    # 开发包只提供 .so 符号链接，实际库在系统运行库里；用精确 soname 链接
    LIBS_STR="-L/usr/lib/x86_64-linux-gnu -l:libibus-1.0.so.5 -l:libgio-2.0.so.0 -l:libgobject-2.0.so.0 -l:libglib-2.0.so.0"
else
    cat >&2 <<'EOF'
[build] 缺少 IBus / GLib 开发头文件。
  可选方案：
    1) 安装开发包：sudo apt install libibus-1.0-dev libglib2.0-dev
    2) 或把开发包解包到某个前缀，并用 DAPENGIME_IBUS_DEV=<前缀> 指向它。
EOF
    exit 1
fi

# --- 端侧神经重排（onnxruntime）：常规构建全平台编入，ort 是硬依赖 ---
# 头：系统 /usr/include、DAPENGIME_ORT_DEV 前缀（libonnxruntime-dev 解包处），
#     或仓库内 vendored 的安卓 include（platforms/android/.../onnxruntime/include，
#     C++ 头平台无关，tools/fetch_onnxruntime.sh 下载）。
# 库：运行库 libonnxruntime.so.1.32（libonnxruntime1.32 包提供），用精确 soname
#     链接 + rpath，与上面 ibus 同款招。头/库任一缺失直接报错（不再降级跳过）。
# DAPENGIME_LITE=1 时整段跳过：ime_rerank.cpp 编成空实现，无需 ort。
ORT_INC=""
RERANK_LIBS=""
if [ "$LITE" = 1 ]; then
    echo "[build] LITE 构建：不编入神经重排，跳过 onnxruntime 头/库"
else
for cand_inc in "/usr/include" "$ORT_DEV/include" \
                "$ROOT/platforms/android/app/src/main/cpp/onnxruntime/include"; do
    if [ -f "$cand_inc/onnxruntime/onnxruntime_cxx_api.h" ]; then
        ORT_INC="-I$cand_inc"
        break
    fi
done
for cand_lib in "/usr/lib/x86_64-linux-gnu" "$ORT_DEV/lib/x86_64-linux-gnu" "$ORT_DEV/lib"; do
    if [ -f "$cand_lib/libonnxruntime.so.1.32" ]; then
        RERANK_LIBS="-L$cand_lib -l:libonnxruntime.so.1.32 -Wl,-rpath,$cand_lib"
        break
    fi
done
if [ -z "$ORT_INC" ] || [ -z "$RERANK_LIBS" ]; then
    echo "[build] 错误: 未找到 onnxruntime 头/库（重排为硬依赖）。" >&2
    echo "[build]   头: sudo apt install libonnxruntime-dev，或设 DAPENGIME_ORT_DEV=<前缀>，" >&2
    echo "[build]       或跑 tools/fetch_onnxruntime.sh（安卓依赖，C++ 头通用）。" >&2
    echo "[build]   库: sudo apt install libonnxruntime1.32" >&2
    echo "[build]   要打不需要重排的小体积版本，用 DAPENGIME_LITE=1。" >&2
    exit 1
fi
echo "[build] 端侧神经重排（onnxruntime）: $ORT_INC | $RERANK_LIBS"
fi

echo "[build] 编译 ibus-engine-dapeng ($VERSION) ..."
# shellcheck disable=SC2086
"$CXX" -std=c++17 -O2 -Wall -Wextra -pthread \
    -DDAPENGIME_VERSION="\"$VERSION\"" \
    $BUILD_DEFS \
    $CFLAGS_STR \
    $ORT_INC \
    -I"$CORE/include" \
    "$HERE/engine.cpp" \
    "$CORE/src/ime_core.cpp" \
    "$CORE/src/ime_t9.cpp" \
    "$CORE/src/ime_session.cpp" \
    "$CORE/src/ime_emoji.cpp" "$CORE/src/ime_english.cpp" "$CORE/src/ime_pro.cpp" \
    "$CORE/src/ime_fst.cpp" \
    "$CORE/src/ime_user_trie.cpp" \
    "$CORE/src/ime_config.cpp" \
    "$CORE/src/ime_tables.cpp" \
    "$CORE/src/ime_fuzzy.cpp" \
    "$CORE/src/ime_sentence.cpp" \
    "$CORE/src/ime_query.cpp" \
    "$CORE/src/ime_query_t9.cpp" \
    "$CORE/src/ime_rerank.cpp" \
    $LIBS_STR \
    $RERANK_LIBS \
    -o "$BUILD/ibus-engine-dapeng"

echo "[build] 完成: $BUILD/ibus-engine-dapeng"

if [ "${1:-}" = "install" ]; then
    PREFIX="$HOME/.local"
    EXEC="$PREFIX/libexec/ibus-engine-dapeng"
    install -Dm755 "$BUILD/ibus-engine-dapeng" "$EXEC"
    mkdir -p "$PREFIX/share/ibus/component"
    sed -e "s|@EXEC@|$EXEC|g" \
        -e "s|@VERSION@|$VERSION|g" "$HERE/dapeng.xml.in" \
        > "$PREFIX/share/ibus/component/dapeng.xml"
    echo "[install] 引擎: $EXEC"
    echo "[install] 组件: $PREFIX/share/ibus/component/dapeng.xml"
fi

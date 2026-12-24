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
VERSION="${DAPENGIME_VERSION:-$(cat "$ROOT/VERSION" 2>/dev/null || echo 0.0.0-dev)}"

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

echo "[build] 编译 ibus-engine-dapeng ($VERSION) ..."
# shellcheck disable=SC2086
"$CXX" -std=c++17 -O2 -Wall -Wextra -pthread \
    -DDAPENGIME_VERSION="\"$VERSION\"" \
    $CFLAGS_STR \
    -I"$CORE/include" \
    "$HERE/engine.cpp" \
    "$CORE/src/ime_core.cpp" \
    "$CORE/src/ime_t9.cpp" \
    "$CORE/src/ime_session.cpp" \
    "$CORE/src/ime_emoji.cpp" "$CORE/src/ime_english.cpp" \
    "$CORE/src/ime_fst.cpp" \
    "$CORE/src/ime_user_trie.cpp" \
    "$CORE/src/ime_config.cpp" \
    "$CORE/src/ime_tables.cpp" \
    "$CORE/src/ime_fuzzy.cpp" \
    "$CORE/src/ime_sentence.cpp" \
    "$CORE/src/ime_query.cpp" \
    "$CORE/src/ime_query_t9.cpp" \
    $LIBS_STR \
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

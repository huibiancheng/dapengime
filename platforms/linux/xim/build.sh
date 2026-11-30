#!/usr/bin/env bash
# 构建独立 XIM 输入法服务器：platforms/linux/xim/build/dapeng-xim
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
CORE="$ROOT/core"
BUILD="$HERE/build"

CXX="${CXX:-g++}"
DEV="${DAPENGIME_X11_DEV:-/tmp/x11-dev/usr}"

mkdir -p "$BUILD"

if pkg-config --exists xcb-imdkit x11 xft 2>/dev/null; then
    echo "[build] 使用 pkg-config 查找 X11/Xft/xcb-imdkit"
    CFLAGS_STR="$(pkg-config --cflags xcb-imdkit x11 xft)"
    LIBS_STR="$(pkg-config --libs xcb-imdkit x11 xft) -lfontconfig -lfreetype"
elif [ -d "$DEV/include/xcb-imdkit" ] && [ -d "$DEV/include/fontconfig" ]; then
    echo "[build] 使用本地开发头文件: $DEV"
    CFLAGS_STR="-I$DEV/include -I$DEV/include/freetype2 -I$DEV/include/fontconfig"
    LIBS_STR="-L/usr/lib/x86_64-linux-gnu -l:libxcb-imdkit.so.1 -l:libxcb.so.1 -l:libX11.so.6 -l:libXft.so.2 -l:libfontconfig.so.1 -l:libfreetype.so.6 -l:libXrender.so.1"
else
    cat >&2 <<'EOF'
[build] 缺少 X11 / Xft / xcb-imdkit 开发头文件。
  可选方案：
    1) 安装开发包：sudo apt install libx11-dev libxft-dev libxcb1-dev libxcb-imdkit-dev libxkbcommon-dev
    2) 或把开发包解包到某个前缀，并用 DAPENGIME_X11_DEV=<前缀> 指向它。
EOF
    exit 1
fi

echo "[build] 编译 dapeng-xim ..."
# shellcheck disable=SC2086
"$CXX" -std=c++17 -O2 -Wall -Wextra -pthread \
    $CFLAGS_STR \
    -I"$CORE/include" \
    "$HERE/main.cpp" \
    "$HERE/candidate_window.cpp" \
    "$CORE/src/ime_core.cpp" \
    "$CORE/src/ime_fst.cpp" \
    "$CORE/src/ime_user_trie.cpp" \
    "$CORE/src/ime_config.cpp" \
    $LIBS_STR \
    -o "$BUILD/dapeng-xim"

echo "[build] 完成: $BUILD/dapeng-xim"

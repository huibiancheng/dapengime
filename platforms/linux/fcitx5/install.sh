#!/usr/bin/env bash
# 构建并安装大鹏输入法 fcitx5 addon
#
#   ./install.sh            安装到系统（/usr，需要 sudo）
#   ./install.sh --user     安装到 ~/.local（不碰系统目录，需自行提供库搜索路径）
#
# 依赖（Debian/Ubuntu）：
#   sudo apt install cmake pkg-config libfcitx5core-dev libfcitx5config-dev \
#                    libfcitx5utils-dev fcitx5-modules-dev
set -euo pipefail

cd "$(dirname "$0")"

MODULE=libdapengime
USER_MODE=0
[[ "${1:-}" == "--user" ]] && USER_MODE=1

if (( USER_MODE )); then
    PREFIX="$HOME/.local"
    DICTDIR="$PREFIX/share/dapengime"
else
    PREFIX="/usr"
    DICTDIR="/usr/share/dapengime"
fi

echo "[1/3] 配置（prefix=$PREFIX）"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$PREFIX" \
      -DDAPENGIME_DATADIR="$DICTDIR"

echo "[2/3] 编译"
cmake --build build -j"$(nproc)"

echo "[3/3] 安装"
if (( USER_MODE )); then
    cmake --install build
    echo
    echo "用户级安装完成。fcitx5 需要能找到 $PREFIX/lib/fcitx5/$MODULE.so，"
    echo "启动前请确保：export LD_LIBRARY_PATH=$PREFIX/lib/fcitx5:\$LD_LIBRARY_PATH"
else
    sudo cmake --install build
fi

echo
echo "然后重启输入法：fcitx5 -r -d，在「配置 → 输入法」里添加「大鹏输入法」"

#!/usr/bin/env bash
# 安装到 ~/Library/Input Methods（无需 root）
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
APP="$HERE/build/DapengIME.app"
DEST="$HOME/Library/Input Methods"

if [ ! -d "$APP" ]; then
    echo "没有找到 $APP，请先运行 ./build.sh" >&2
    exit 1
fi

mkdir -p "$DEST"
rm -rf "$DEST/DapengIME.app"
cp -R "$APP" "$DEST/"

killall DapengIME 2>/dev/null || true

echo "已安装到: $DEST/DapengIME.app"
echo
echo "接下来手动操作："
echo "  1. 注销并重新登录（或重启）；"
echo "  2. 打开 系统设置 → 键盘 → 输入法（Input Sources）；"
echo "  3. 点 +，选择 中文（简体）→ 大鹏输入法 / Dapeng，添加；"
echo "  4. 用 Ctrl+Space 切换到它。"
echo
echo "如果列表里没有出现，检查："
echo "  log stream --predicate 'process == \"DapengIME\"' --level debug"

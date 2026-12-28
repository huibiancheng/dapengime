#!/usr/bin/env bash
# 构建 Linux 设置程序（Flutter 桌面壳），产物在 build/linux/x64/release/bundle。
#
# 依赖：flutter、clang、cmake、ninja-build、pkg-config、
#       libgtk-3-dev、libayatana-appindicator3-dev
# 用法：./build_linux.sh [release|debug]
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODE="${1:-release}"

cd "$HERE"
flutter pub get
flutter build linux "--$MODE"

echo "[settings] 完成: $HERE/build/linux/x64/$MODE/bundle"

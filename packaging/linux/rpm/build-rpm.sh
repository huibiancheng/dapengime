#!/usr/bin/env bash
# 构建 dapeng-ime 的 RPM 安装包
# 依赖：rpm-build（Fedora: dnf install rpm-build；Debian/Ubuntu: apt install rpm）
# 用法：./packaging/linux/rpm/build-rpm.sh [版本号]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
VERSION="${1:-0.1.0}"
WORK="$HERE/build"
SRC="$WORK/dapeng-ime-$VERSION"
OUT="$HERE/dist"

command -v rpmbuild >/dev/null 2>&1 || {
    echo "[rpm] 未找到 rpmbuild。请先安装：sudo apt install rpm 或 sudo dnf install rpm-build" >&2
    exit 1
}

echo "[rpm] 准备源码树 ..."
rm -rf "$WORK"
mkdir -p "$SRC/data" "$SRC/platforms/linux"
cp -a "$ROOT/core" "$SRC/core"
cp -a "$ROOT/platforms/linux/ibus" "$SRC/platforms/linux/ibus"
rm -rf "$SRC/platforms/linux/ibus/build"
for f in base.fst keys.bin candidates.bin abbrev.bin bigram_seed.bin word_bigram.bin emoji.bin; do
    cp "$ROOT/data/$f" "$SRC/data/$f"
done
cp "$ROOT/README.md" "$SRC/README.md"
sed -i "s/^Version:.*/Version:        $VERSION/" "$HERE/dapeng-ime.spec"
tar -C "$WORK" -czf "$WORK/dapeng-ime-$VERSION.tar.gz" "dapeng-ime-$VERSION"

echo "[rpm] 开始构建 ..."
rpmbuild -bb \
    --define "_topdir $WORK/rpmbuild" \
    --define "_sourcedir $WORK" \
    "$HERE/dapeng-ime.spec"

mkdir -p "$OUT"
find "$WORK/rpmbuild/RPMS" -name '*.rpm' -exec cp {} "$OUT/" \;
echo "[rpm] 完成："
ls -1 "$OUT"/*.rpm

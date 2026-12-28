#!/usr/bin/env bash
# 构建 dapeng-ime 的 RPM 安装包
# 依赖：rpm-build（Fedora: dnf install rpm-build；Debian/Ubuntu: apt install rpm）
# 用法：./packaging/linux/rpm/build-rpm.sh [版本号]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
VERSION="${1:-$(cat "$ROOT/VERSION" 2>/dev/null || echo 0.0.0-dev)}"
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
for f in base.fst keys.bin candidates.bin abbrev.bin initial.bin bigram_seed.bin word_bigram.bin word_trigram.bin word_unigram.bin emoji.bin; do
    cp "$ROOT/data/$f" "$SRC/data/$f"
done
cp "$ROOT/README.md" "$SRC/README.md"
cp "$ROOT/VERSION" "$SRC/VERSION"
# GPL-3.0 要求分发二进制时附许可文本：LICENSE + LICENSES/（GPL 全文 + 商业授权说明）
cp "$ROOT/LICENSE" "$SRC/LICENSE"
cp -a "$ROOT/LICENSES" "$SRC/LICENSES"
SPEC="$WORK/dapeng-ime.spec"
cp "$HERE/dapeng-ime.spec" "$SPEC"
sed -i "s/^Version:.*/Version:        $VERSION/" "$SPEC"
tar -C "$WORK" -czf "$WORK/dapeng-ime-$VERSION.tar.gz" "dapeng-ime-$VERSION"

echo "[rpm] 开始构建 ..."
# --nodeps：spec 里的 BuildRequires 是 Fedora 包名（gcc-c++/glib2-devel/ibus-devel），
# Debian/Ubuntu 的 rpm 认不出来。实际依赖由 platforms/linux/ibus/build.sh 检查并给出提示。
rpmbuild -bb \
    --nodeps \
    --define "_topdir $WORK/rpmbuild" \
    --define "_sourcedir $WORK" \
    "$SPEC"

mkdir -p "$OUT"
find "$WORK/rpmbuild/RPMS" -name '*.rpm' -exec cp {} "$OUT/" \;
echo "[rpm] 完成："
ls -1 "$OUT"/*.rpm

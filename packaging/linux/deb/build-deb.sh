#!/usr/bin/env bash
# 构建 dapeng-ime 的 Debian 安装包（无需 root）
# 用法：./packaging/linux/deb/build-deb.sh [版本号]
set -euo pipefail
umask 022

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
VERSION="${1:-$(cat "$ROOT/VERSION" 2>/dev/null || echo 0.0.0-dev)}"
ARCH="$(dpkg --print-architecture)"
MAINTAINER="Dong Peng <peng.dong.1983@gmail.com>"

WORK="$HERE/build"
STAGE="$WORK/stage"
OUT="$HERE/dist"

echo "[deb] 编译 IBus 引擎 ($VERSION) ..."
DAPENGIME_VERSION="$VERSION" "$ROOT/platforms/linux/ibus/build.sh" >/dev/null
ENGINE="$ROOT/platforms/linux/ibus/build/ibus-engine-dapeng"
[ -x "$ENGINE" ] || { echo "[deb] 未生成引擎: $ENGINE" >&2; exit 1; }

rm -rf "$WORK"
mkdir -p "$STAGE/DEBIAN" \
         "$STAGE/usr/libexec" \
         "$STAGE/usr/share/ibus/component" \
         "$STAGE/usr/share/dapengime" \
         "$STAGE/usr/share/doc/dapeng-ime"

install -m755 "$ENGINE" "$STAGE/usr/libexec/ibus-engine-dapeng"
sed -e "s|@EXEC@|/usr/libexec/ibus-engine-dapeng|g" \
    -e "s|@VERSION@|$VERSION|g" \
    "$ROOT/platforms/linux/ibus/dapeng.xml.in" \
    > "$STAGE/usr/share/ibus/component/dapeng.xml"

for f in base.fst keys.bin candidates.bin abbrev.bin initial.bin bigram_seed.bin word_bigram.bin emoji.bin; do
    install -m644 "$ROOT/data/$f" "$STAGE/usr/share/dapengime/$f"
done

cat > "$STAGE/usr/share/doc/dapeng-ime/README.md" <<'EOF'
大鹏拼音 · IBus 引擎

安装后重启 IBus（ibus-daemon -drx），在 ibus-setup 中添加「大鹏拼音」，
或直接执行：ibus engine dapeng

词典位于 /usr/share/dapengime，用户词频写入 ~/.local/share/dapengime/user-ibus.txt。
EOF

SIZE="$(du -sk "$STAGE/usr" | cut -f1)"
cat > "$STAGE/DEBIAN/control" <<EOF
Package: dapeng-ime
Version: $VERSION
Section: utils
Priority: optional
Architecture: $ARCH
Installed-Size: $SIZE
Depends: ibus (>= 1.5.0), libibus-1.0-5, libglib2.0-0, libstdc++6
Maintainer: $MAINTAINER
Description: Dapeng Pinyin input method engine for IBus
 A Chinese pinyin input method engine for IBus built on the shared
 dapengime core. It provides full pinyin, abbreviated pinyin and
 bigram-based whole-sentence candidates.
EOF

mkdir -p "$OUT"
DEB="$OUT/dapeng-ime_${VERSION}_${ARCH}.deb"
dpkg-deb --root-owner-group -Zxz --build "$STAGE" "$DEB" >/dev/null
echo "[deb] 完成: $DEB"

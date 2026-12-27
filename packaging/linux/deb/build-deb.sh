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

for f in base.fst keys.bin candidates.bin abbrev.bin initial.bin bigram_seed.bin word_bigram.bin word_trigram.bin word_unigram.bin emoji.bin; do
    install -m644 "$ROOT/data/$f" "$STAGE/usr/share/dapengime/$f"
done
install -m644 "$ROOT/data/dicts.json" "$STAGE/usr/share/dapengime/dicts.json"

# 端侧神经重排模型（msime/pinyin-ime-keystroke-reranker-8M，Apache-2.0）：
# 装进 /usr/share/dapengime/reranker/，引擎按 <词库目录>/reranker 派生路径加载；
# 模型缺失时 NeuralRerankOpen 返回 nullptr，整句重排自动关闭（优雅降级）。
# LICENSE/NOTICE 一并放进 doc 目录满足 Apache-2.0 署名要求。
RERANKER_MODEL="$ROOT/models/reranker-8m"
if [ -f "$RERANKER_MODEL/lm_step.ort" ]; then
    echo "[deb] 打包神经重排模型: $RERANKER_MODEL"
    mkdir -p "$STAGE/usr/share/dapengime/reranker"
    install -m644 "$RERANKER_MODEL/lm_step.ort" \
                  "$RERANKER_MODEL/model.json" \
                  "$RERANKER_MODEL/vocab.json" \
                  "$STAGE/usr/share/dapengime/reranker/"
    install -m644 "$RERANKER_MODEL/LICENSE" "$RERANKER_MODEL/NOTICE" \
                  "$STAGE/usr/share/doc/dapeng-ime/" 2>/dev/null || true
else
    echo "[deb] 警告: 未找到重排模型 $RERANKER_MODEL/lm_step.ort，跳过（整句重排不可用）。" >&2
fi

# 设置程序（Flutter）：有构建产物就一并装进包，没有就只装引擎。
# 先跑 apps/settings/build_linux.sh 生成，或用 DAPENGIME_SETTINGS_BUNDLE 指定。
SETTINGS_BUNDLE="${DAPENGIME_SETTINGS_BUNDLE:-$ROOT/apps/settings/build/linux/x64/release/bundle}"
DEPS="ibus (>= 1.5.0), libibus-1.0-5, libglib2.0-0, libstdc++6"
# 引擎链接了 onnxruntime 就必须声明运行库依赖（精确 soname libonnxruntime.so.1.32
# 由 libonnxruntime1.32 包提供）；没编重排的引擎不链接它，就不声明这个依赖。
if ldd "$ENGINE" 2>/dev/null | grep -q libonnxruntime; then
    DEPS="$DEPS, libonnxruntime1.32"
fi
if [ -x "$SETTINGS_BUNDLE/dapeng_settings" ]; then
    echo "[deb] 打包设置程序: $SETTINGS_BUNDLE"
    mkdir -p "$STAGE/usr/lib/dapengime/settings" \
             "$STAGE/usr/bin" \
             "$STAGE/usr/share/applications" \
             "$STAGE/usr/share/icons/hicolor/256x256/apps"
    cp -r "$SETTINGS_BUNDLE/." "$STAGE/usr/lib/dapengime/settings/"
    ln -sf /usr/lib/dapengime/settings/dapeng_settings "$STAGE/usr/bin/dapeng-settings"
    install -m644 "$ROOT/packaging/linux/dapeng-settings.desktop" \
        "$STAGE/usr/share/applications/dapeng-settings.desktop"
    install -m644 "$ROOT/packaging/linux/icons/dapengime.png" \
        "$STAGE/usr/share/icons/hicolor/256x256/apps/dapengime.png"
    DEPS="$DEPS, libgtk-3-0, libayatana-appindicator3-1"
else
    echo "[deb] 跳过设置程序（未找到 $SETTINGS_BUNDLE）" >&2
fi

cat > "$STAGE/usr/share/doc/dapeng-ime/README.md" <<'EOF'
大鹏拼音 · IBus 引擎

安装后重启 IBus（ibus-daemon -drx），在 ibus-setup 中添加「大鹏拼音」，
或直接执行：ibus engine dapeng

词典位于 /usr/share/dapengime，用户词频写入 ~/.local/share/dapengime/user-ibus.txt。

整句候选带端侧神经重排（msime/pinyin-ime-keystroke-reranker-8M，模型在
/usr/share/dapengime/reranker/，按左上下文给整句打分、置信门控排序）。
想临时关掉重排对比效果：DAPENGIME_RERANK=0 ibus-daemon -drx。
EOF

SIZE="$(du -sk "$STAGE/usr" | cut -f1)"
cat > "$STAGE/DEBIAN/control" <<EOF
Package: dapeng-ime
Version: $VERSION
Section: utils
Priority: optional
Architecture: $ARCH
Installed-Size: $SIZE
Depends: $DEPS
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

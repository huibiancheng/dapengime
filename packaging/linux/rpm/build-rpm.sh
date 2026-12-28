#!/usr/bin/env bash
# 构建 dapeng-ime 的 RPM 安装包（无需 root）
#
# 功能与 deb（packaging/linux/deb/build-deb.sh）对齐：
#   - 端侧神经重排：onnxruntime 头文件随源码树打包供编译，运行库 + 依赖闭包
#     私有打包进 %{_libdir}/dapengime/（libdapeng_ort.so.1 独立 SONAME），模型同装；
#     缺头/缺库/缺 patchelf 时自动跳过重排（优雅降级）
#   - Flutter 设置程序：有构建产物就装（dapeng-settings + 桌面条目 + 图标），
#     没有则从 spec 删掉对应 %files 与 gtk3/ayatana Requires
#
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
cp "$ROOT/data/dicts.json" "$SRC/data/dicts.json"
cp "$ROOT/README.md" "$SRC/README.md"
cp "$ROOT/VERSION" "$SRC/VERSION"

# 项目许可证（GPL-3.0 + 商业授权双重；GPL 分发二进制要求附许可文本）
cp "$ROOT/LICENSE" "$SRC/LICENSE"
cp -a "$ROOT/LICENSES" "$SRC/LICENSES"

# onnxruntime 头文件（编重排器用；运行库由 build.sh 从系统/前缀探测）
ORT_INC_SRC="$ROOT/platforms/android/app/src/main/cpp/onnxruntime/include"
if [ -f "$ORT_INC_SRC/onnxruntime/onnxruntime_cxx_api.h" ]; then
    mkdir -p "$SRC/ort-dev"
    cp -a "$ORT_INC_SRC" "$SRC/ort-dev/include"
else
    echo "[rpm] 警告: 未找到 onnxruntime 头文件，引擎将不含神经重排" >&2
fi

# 端侧神经重排模型（Apache-2.0，署名文件随包）
RERANKER_MODEL="$ROOT/models/reranker-8m"
if [ -f "$RERANKER_MODEL/lm_step.ort" ]; then
    mkdir -p "$SRC/models/reranker-8m"
    cp "$RERANKER_MODEL/lm_step.ort" "$RERANKER_MODEL/model.json" \
       "$RERANKER_MODEL/vocab.json" "$RERANKER_MODEL/LICENSE" "$RERANKER_MODEL/NOTICE" \
       "$SRC/models/reranker-8m/"
else
    echo "[rpm] 警告: 未找到重排模型，rpm 将不含端侧重排" >&2
fi

# Flutter 设置程序（有构建产物就打包；先跑 apps/settings/build_linux.sh 生成）
SETTINGS_BUNDLE="$ROOT/apps/settings/build/linux/x64/release/bundle"
HAS_SETTINGS=0
if [ -x "$SETTINGS_BUNDLE/dapeng_settings" ]; then
    HAS_SETTINGS=1
    mkdir -p "$SRC/settings-bundle"
    cp -a "$SETTINGS_BUNDLE/." "$SRC/settings-bundle/"
else
    echo "[rpm] 警告: 未找到设置程序 bundle，rpm 将不含设置程序" >&2
fi

# 桌面条目 + 图标（随设置程序安装）
mkdir -p "$SRC/packaging/linux/icons"
cp "$ROOT/packaging/linux/dapeng-settings.desktop" "$SRC/packaging/linux/"
cp "$ROOT/packaging/linux/icons/dapengime.png" "$SRC/packaging/linux/icons/"

SPEC="$WORK/dapeng-ime.spec"
cp "$HERE/dapeng-ime.spec" "$SPEC"
sed -i "s/^Version:.*/Version:        $VERSION/" "$SPEC"
if [ "$HAS_SETTINGS" -eq 0 ]; then
    # 无设置程序：删掉其运行库依赖与 %files 条目，避免 rpmbuild 报文件缺失
    sed -i '/^Requires:       gtk3$/d' "$SPEC"
    sed -i '/^Requires:       ayatana-appindicator-gtk3$/d' "$SPEC"
    sed -i '\|^%{_bindir}/dapeng-settings$|d' "$SPEC"
    sed -i '\|^%{_datadir}/applications/dapeng-settings.desktop$|d' "$SPEC"
    sed -i '\|^%{_datadir}/icons/hicolor/256x256/apps/dapengime.png$|d' "$SPEC"
fi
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

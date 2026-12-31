#!/usr/bin/env bash
# 构建 dapeng-ime 的 Debian 安装包（无需 root）
# 用法：./packaging/linux/deb/build-deb.sh [--lite] [版本号]
#   --lite  精简版：不编入神经重排（不依赖 onnxruntime）、不装 ngram 表与重排
#           模型，只装基础词库；包名 dapeng-ime-lite，与常规版互斥。
#           可选环境变量：
#             DAPENGIME_LITE_ABBREV=0  连简拼索引 abbrev.bin（4.5MB）也不装
#             DAPENGIME_LITE_EMOJI=0   连表情索引 emoji.bin（0.5MB）也不装
set -euo pipefail
umask 022

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
LITE=0
VERSION=""
for arg in "$@"; do
    case "$arg" in
        --lite) LITE=1 ;;
        *)      VERSION="$arg" ;;
    esac
done
VERSION="${VERSION:-$(cat "$ROOT/VERSION" 2>/dev/null || echo 0.0.0-dev)}"
if [ "$LITE" = 1 ]; then PKG="dapeng-ime-lite"; else PKG="dapeng-ime"; fi
ARCH="$(dpkg --print-architecture)"
MAINTAINER="Dong Peng <peng.dong.1983@gmail.com>"

WORK="$HERE/build"
STAGE="$WORK/stage"
OUT="$HERE/dist"
DOC="$STAGE/usr/share/doc/$PKG"

if [ "$LITE" = 1 ]; then BUILD_KIND="lite"; else BUILD_KIND="full"; fi
echo "[deb] 编译 IBus 引擎 ($VERSION, $BUILD_KIND) ..."
if [ "$LITE" = 1 ]; then
    DAPENGIME_LITE=1 DAPENGIME_VERSION="$VERSION" "$ROOT/platforms/linux/ibus/build.sh" >/dev/null
else
    DAPENGIME_VERSION="$VERSION" "$ROOT/platforms/linux/ibus/build.sh" >/dev/null
fi
ENGINE="$ROOT/platforms/linux/ibus/build/ibus-engine-dapeng"
[ -x "$ENGINE" ] || { echo "[deb] 未生成引擎: $ENGINE" >&2; exit 1; }

rm -rf "$WORK"
mkdir -p "$STAGE/DEBIAN" \
         "$STAGE/usr/libexec" \
         "$STAGE/usr/lib/dapengime" \
         "$STAGE/usr/share/ibus/component" \
         "$STAGE/usr/share/dapengime" \
         "$DOC"

install -m755 "$ENGINE" "$STAGE/usr/libexec/ibus-engine-dapeng"
sed -e "s|@EXEC@|/usr/libexec/ibus-engine-dapeng|g" \
    -e "s|@VERSION@|$VERSION|g" \
    "$ROOT/platforms/linux/ibus/dapeng.xml.in" \
    > "$STAGE/usr/share/ibus/component/dapeng.xml"

# 词典文件：基础词库（base.fst/keys.bin/candidates.bin）是必需件。
# 常规版带全部 ngram 表；lite 版默认不带 ngram（只影响排序质量），
# 简拼与表情索引默认保留，可用环境变量进一步裁掉。
if [ "$LITE" = 1 ]; then
    DICT_FILES="base.fst keys.bin candidates.bin initial.bin"
    if [ "${DAPENGIME_LITE_ABBREV:-1}" = 1 ]; then DICT_FILES="$DICT_FILES abbrev.bin"; fi
    if [ "${DAPENGIME_LITE_EMOJI:-1}" = 1 ]; then DICT_FILES="$DICT_FILES emoji.bin"; fi
else
    DICT_FILES="base.fst keys.bin candidates.bin abbrev.bin initial.bin bigram_seed.bin word_bigram.bin word_trigram.bin word_unigram.bin emoji.bin"
fi
for f in $DICT_FILES; do
    install -m644 "$ROOT/data/$f" "$STAGE/usr/share/dapengime/$f"
done
install -m644 "$ROOT/data/dicts.json" "$STAGE/usr/share/dapengime/dicts.json"

# 项目许可证（GPL-3.0 + 商业授权双重）：GPL-3.0 第 6 条要求分发二进制时附
# 许可文本，把 LICENSE 与 LICENSES/（GPL-3.0 全文 + 商业授权说明）装进 doc。
install -m644 "$ROOT/LICENSE" "$DOC/LICENSE"
if [ -d "$ROOT/LICENSES" ]; then
    install -m644 "$ROOT/LICENSES/"* "$DOC/" 2>/dev/null || true
fi

# 端侧神经重排模型（msime/pinyin-ime-keystroke-reranker-8M，Apache-2.0）：
# 装进 /usr/share/dapengime/reranker/，引擎按 <词库目录>/reranker 派生路径加载；
# 模型缺失时 NeuralRerankOpen 返回 nullptr，整句重排自动关闭（优雅降级）。
# LICENSE/NOTICE 一并放进 doc 目录满足 Apache-2.0 署名要求。
# lite 版引擎未编入重排，模型与许可都不进包。
RERANKER_MODEL="$ROOT/models/reranker-8m"
if [ "$LITE" = 1 ]; then
    echo "[deb] lite 构建：跳过神经重排模型"
elif [ -f "$RERANKER_MODEL/lm_step.ort" ]; then
    echo "[deb] 打包神经重排模型: $RERANKER_MODEL"
    mkdir -p "$STAGE/usr/share/dapengime/reranker"
    install -m644 "$RERANKER_MODEL/lm_step.ort" \
                  "$RERANKER_MODEL/model.json" \
                  "$RERANKER_MODEL/vocab.json" \
                  "$STAGE/usr/share/dapengime/reranker/"
    install -m644 "$RERANKER_MODEL/LICENSE" "$RERANKER_MODEL/NOTICE" \
                  "$DOC/" 2>/dev/null || true
else
    echo "[deb] 警告: 未找到重排模型 $RERANKER_MODEL/lm_step.ort，跳过（整句重排不可用）。" >&2
fi

# --- 私有打包 onnxruntime 运行库 + 依赖闭包（彻底摆脱发行版 libonnxruntime1.32）---
# Debian 把 libonnxruntime.so.1.32 拆成 ~99 个共享库分发，只拷本体不够：私有库一
# 加载就会因找不到子库（libonnx/libXNNPACK/libprotobuf-lite/libabsl_* 等）而失败。
# 这里把引擎链接的 onnxruntime 及其全部非基础依赖拷进 /usr/lib/dapengime/，子库按
# DT_NEEDED 名落盘（动态链接器按名字找库）；onnxruntime 本体改名 libdapeng_ort.so.1
# （独立 SONAME，杜绝与系统库混淆）并设私有 rpath；引擎 DT_NEEDED 改指私有库、
# rpath 指向 /usr/lib/dapengime。control 不再声明发行版依赖。
STAGED_ENGINE="$STAGE/usr/libexec/ibus-engine-dapeng"
ORT_PRIVATE=0
ORT_SONAME="$(readelf -d "$STAGED_ENGINE" 2>/dev/null | sed -n 's/.*Shared library: \[\(libonnxruntime[^]]*\)\].*/\1/p' | head -1)"
if [ -n "$ORT_SONAME" ]; then
    ORT_RPATH="$(readelf -d "$STAGED_ENGINE" 2>/dev/null | sed -n 's/.*Library runpath: \[\(.*\)\].*/\1/p' | head -1)"
    ORT_SO=""
    IFS=':' read -ra _RPS <<< "$ORT_RPATH"
    for d in "${_RPS[@]}"; do
        [ -n "$d" ] && [ -e "$d/$ORT_SONAME" ] && ORT_SO="$(readlink -f "$d/$ORT_SONAME")" && break
    done
    if [ -z "$ORT_SO" ]; then
        for d in /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu /usr/lib; do
            [ -e "$d/$ORT_SONAME" ] && ORT_SO="$(readlink -f "$d/$ORT_SONAME")" && break
        done
    fi
    PATCHelf="$(command -v patchelf || echo "$HOME/.local/bin/patchelf")"
    if [ -n "$ORT_SO" ] && [ -f "$ORT_SO" ] && [ -x "$PATCHelf" ]; then
        echo "[deb] 私有打包 onnxruntime + 依赖闭包 -> /usr/lib/dapengime/ ..."
        python3 - "$ORT_SO" "$STAGE/usr/lib/dapengime" <<'PYEOF'
import subprocess, os, sys, re, shutil
ort, dest = sys.argv[1], sys.argv[2]
BASE = re.compile(r'^lib(c|m|gcc_s|stdc\+\+|pthread|dl|rt)\.so|^ld-linux')
def needed(p):
    out = subprocess.run(['readelf','-d',p],capture_output=True,text=True).stdout
    return re.findall(r'\(NEEDED\).*?\[(.*?)\]', out)
def find(n):
    for d in ['/usr/lib/x86_64-linux-gnu','/lib/x86_64-linux-gnu','/usr/lib']:
        p = os.path.join(d, n)
        if os.path.exists(p):
            return os.path.realpath(p)
    return None
seen = set()
def walk(name, path):
    if name in seen:
        return
    seen.add(name)
    shutil.copy2(path, os.path.join(dest, name))
    for n in needed(path):
        if BASE.match(n) or n in seen:
            continue
        f = find(n)
        if f:
            walk(n, f)
for n in needed(ort):
    if BASE.match(n):
        continue
    f = find(n)
    if f:
        walk(n, f)
print(f"[deb]   已拷贝 {len(seen)} 个依赖子库")
PYEOF
        install -m644 "$ORT_SO" "$STAGE/usr/lib/dapengime/libdapeng_ort.so.1"
        "$PATCHelf" --set-soname libdapeng_ort.so.1 "$STAGE/usr/lib/dapengime/libdapeng_ort.so.1"
        "$PATCHelf" --set-rpath /usr/lib/dapengime "$STAGE/usr/lib/dapengime/libdapeng_ort.so.1"
        "$PATCHelf" --replace-needed "$ORT_SONAME" libdapeng_ort.so.1 "$STAGED_ENGINE"
        "$PATCHelf" --set-rpath /usr/lib/dapengime "$STAGED_ENGINE"
        ORT_PRIVATE=1
        echo "[deb]   onnxruntime -> libdapeng_ort.so.1（独立 SONAME），引擎已改指私有库"
        # onnxruntime 是 MIT 许可；把发行版 copyright（含各依赖许可说明）放进 doc 满足署名
        if [ -f /usr/share/doc/libonnxruntime1.32/copyright ]; then
            install -m644 /usr/share/doc/libonnxruntime1.32/copyright \
                "$DOC/onnxruntime-LICENSE" 2>/dev/null || true
        fi
    else
        echo "[deb] 警告: 无法私有打包 onnxruntime（缺库或缺 patchelf），回退发行版依赖" >&2
    fi
fi

# 设置程序（Flutter）：有构建产物就一并装进包，没有就只装引擎。
# 先跑 apps/settings/build_linux.sh 生成，或用 DAPENGIME_SETTINGS_BUNDLE 指定。
SETTINGS_BUNDLE="${DAPENGIME_SETTINGS_BUNDLE:-$ROOT/apps/settings/build/linux/x64/release/bundle}"
DEPS="ibus (>= 1.5.0), libibus-1.0-5, libglib2.0-0, libstdc++6"
# onnxruntime 已私有打包进 /usr/lib/dapengime/（libdapeng_ort.so.1 + 依赖闭包，
# 引擎经 rpath 加载），不再声明发行版 libonnxruntime1.32 依赖；仅当私有打包失败、
# 引擎仍链接发行版 onnxruntime 时，才兜底声明该依赖。
if [ "$ORT_PRIVATE" -ne 1 ] && readelf -d "$STAGED_ENGINE" 2>/dev/null | grep -q libonnxruntime; then
    DEPS="$DEPS, libonnxruntime1.32"
fi
if [ "$LITE" = 1 ]; then
    echo "[deb] lite 构建：跳过设置程序（Flutter，体积大且非输入必需）"
elif [ -x "$SETTINGS_BUNDLE/dapeng_settings" ]; then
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

if [ "$LITE" = 1 ]; then
    cat > "$DOC/README.md" <<'EOF'
大鹏拼音 · IBus 引擎（lite 版）

安装后重启 IBus（ibus-daemon -drx），在 ibus-setup 中添加「大鹏拼音」，
或直接执行：ibus engine dapeng

词典位于 /usr/share/dapengime，用户词频写入 ~/.local/share/dapengime/user-ibus.txt。

本版为精简构建：不含端侧神经重排模型，也不含词级/字级 ngram 搭配表，
只带基础词库。全拼、简拼、整句组句、用户词频学习均正常，整句的歧义
消解与排序质量弱于常规版。需要更好的候选排序请安装 dapeng-ime。
EOF
else
    cat > "$DOC/README.md" <<'EOF'
大鹏拼音 · IBus 引擎

安装后重启 IBus（ibus-daemon -drx），在 ibus-setup 中添加「大鹏拼音」，
或直接执行：ibus engine dapeng

词典位于 /usr/share/dapengime，用户词频写入 ~/.local/share/dapengime/user-ibus.txt。

整句候选带端侧神经重排（msime/pinyin-ime-keystroke-reranker-8M，模型在
/usr/share/dapengime/reranker/，按左上下文给整句打分、置信门控排序）。
想临时关掉重排对比效果：DAPENGIME_RERANK=0 ibus-daemon -drx。
EOF
fi

SIZE="$(du -sk "$STAGE/usr" | cut -f1)"
if [ "$LITE" = 1 ]; then
    # 与常规版装同一批路径，必须互斥：装 lite 会替换常规版，反之亦然。
    EXTRA_CTRL="Conflicts: dapeng-ime
Replaces: dapeng-ime
Provides: dapeng-ime"
    DESC_SHORT="Dapeng Pinyin input method engine for IBus (lite)"
    DESC_LONG=" A slim build of the dapengime core for IBus: full and abbreviated
 pinyin with dictionary-only whole-sentence decoding. Ships without the neural
 reranker and ngram tables, so it needs no onnxruntime and installs small."
else
    EXTRA_CTRL=""
    DESC_SHORT="Dapeng Pinyin input method engine for IBus"
    DESC_LONG=" A Chinese pinyin input method engine for IBus built on the shared
 dapengime core. It provides full pinyin, abbreviated pinyin and
 bigram-based whole-sentence candidates."
fi
cat > "$STAGE/DEBIAN/control" <<EOF
Package: $PKG
Version: $VERSION
Section: utils
Priority: optional
Architecture: $ARCH
Installed-Size: $SIZE
Depends: $DEPS
License: GPL-3.0-only
Maintainer: $MAINTAINER
Description: $DESC_SHORT
$DESC_LONG
EOF
# 常规版 EXTRA_CTRL 为空时上面会留一个空行，dpkg 会把它当成第二个 stanza 报错；
# 删掉 control 里的空行再打包。
sed -i '/^$/d' "$STAGE/DEBIAN/control"

mkdir -p "$OUT"
DEB="$OUT/${PKG}_${VERSION}_${ARCH}.deb"
dpkg-deb --root-owner-group -Zxz --build "$STAGE" "$DEB" >/dev/null
echo "[deb] 完成: $DEB"

# 这不是发行版官方包，不需要 debuginfo 子包；
# 关掉它还能避免 Debian 的 rpm 缺少 eu-strip 时构建失败。
%global debug_package %{nil}

Name:           dapeng-ime
Version:        0.1.11
Release:        1%{?dist}
Summary:        Dapeng Pinyin input method engine for IBus
License:        GPL-3.0-only
# 双重授权：开源默认 GPL-3.0；企业闭源集成/分发须向版权人购买商业授权，
# 详见仓库 LICENSE 与 LICENSES/COMMERCIAL.md。
URL:            https://github.com/huibiancheng/dapengime
Source0:        %{name}-%{version}.tar.gz
BuildRequires:  gcc-c++
BuildRequires:  ibus-devel
BuildRequires:  glib2-devel
Requires:       ibus >= 1.5
Requires:       libibus-1.0
Requires:       glib2
Requires:       libstdc++
# 设置程序（Flutter/GTK + 托盘）的运行库。引擎与 onnxruntime 已私有打包进
# %{_libdir}/dapengime/（libdapeng_ort.so.1 + 依赖闭包），不声明发行版 ORT 依赖。
# 构建机若无设置程序 bundle，build-rpm.sh 会删掉这两行与对应 %files 条目。
Requires:       gtk3
Requires:       ayatana-appindicator-gtk3

%description
A Chinese pinyin input method engine for IBus built on the shared
dapengime core. It provides full pinyin, abbreviated pinyin and
bigram-based whole-sentence candidates, with optional on-device
neural reranking (private onnxruntime, no distribution dependency)
and an optional Flutter settings app.

%prep
%setup -q

%build
cd platforms/linux/ibus
export DAPENGIME_VERSION=%{version}
# onnxruntime 头文件随源码树打包（ort-dev/，来自 tools/fetch_onnxruntime.sh 产物），
# build.sh 检测到头与运行库就编入神经重排；缺任一样自动跳过（优雅降级）。
export DAPENGIME_ORT_DEV="$PWD/../../ort-dev"
./build.sh

%install
rm -rf %{buildroot}
PRIVDIR="%{_libdir}/dapengime"
mkdir -p "$PRIVDIR"
install -Dm755 platforms/linux/ibus/build/ibus-engine-dapeng \
    %{buildroot}%{_libexecdir}/ibus-engine-dapeng
mkdir -p %{buildroot}%{_datadir}/ibus/component
sed -e "s|@EXEC@|%{_libexecdir}/ibus-engine-dapeng|g" \
    -e "s|@VERSION@|%{version}|g" \
    platforms/linux/ibus/dapeng.xml.in \
    > %{buildroot}%{_datadir}/ibus/component/dapeng.xml
mkdir -p %{buildroot}%{_datadir}/dapengime
for f in base.fst keys.bin candidates.bin abbrev.bin initial.bin bigram_seed.bin word_bigram.bin word_trigram.bin word_unigram.bin emoji.bin; do
    install -m644 "data/$f" "%{buildroot}%{_datadir}/dapengime/$f"
done
install -m644 data/dicts.json "%{buildroot}%{_datadir}/dapengime/dicts.json"

# 端侧神经重排模型（装进 <词库目录>/reranker/，引擎按派生路径加载；
# 模型缺失时 NeuralRerankOpen 返回 nullptr，整句重排自动关闭——优雅降级）。
if [ -f models/reranker-8m/lm_step.ort ]; then
    mkdir -p "%{buildroot}%{_datadir}/dapengime/reranker"
    install -m644 models/reranker-8m/lm_step.ort models/reranker-8m/model.json \
        models/reranker-8m/vocab.json "%{buildroot}%{_datadir}/dapengime/reranker/"
    # Apache-2.0 署名：模型 LICENSE/NOTICE 随包
    install -m644 models/reranker-8m/LICENSE models/reranker-8m/NOTICE \
        "%{buildroot}%{_datadir}/dapengime/" 2>/dev/null || true
fi

# --- 私有打包 onnxruntime 运行库 + 依赖闭包（与 deb build-deb.sh 同款）---
# 把引擎链接的 onnxruntime 及其全部非基础依赖拷进 %{_libdir}/dapengime/，
# 子库按 DT_NEEDED 名落盘；本体改名 libdapeng_ort.so.1（独立 SONAME，杜绝与
# 系统库混淆）并设私有 rpath；引擎 DT_NEEDED 改指私有库。
STAGED_ENGINE="%{buildroot}%{_libexecdir}/ibus-engine-dapeng"
ORT_SONAME="$(readelf -d "$STAGED_ENGINE" 2>/dev/null | sed -n 's/.*Shared library: \[\(libonnxruntime[^]]*\)\].*/\1/p' | head -1)"
if [ -n "$ORT_SONAME" ]; then
    ORT_RPATH="$(readelf -d "$STAGED_ENGINE" 2>/dev/null | sed -n 's/.*Library runpath: \[\(.*\)\].*/\1/p' | head -1)"
    ORT_SO=""
    IFS=':' read -ra _RPS <<< "$ORT_RPATH"
    for d in "${_RPS[@]}"; do
        [ -n "$d" ] && [ -e "$d/$ORT_SONAME" ] && ORT_SO="$(readlink -f "$d/$ORT_SONAME")" && break
    done
    if [ -z "$ORT_SO" ]; then
        for d in /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu /usr/lib /usr/lib64; do
            [ -e "$d/$ORT_SONAME" ] && ORT_SO="$(readlink -f "$d/$ORT_SONAME")" && break
        done
    fi
    PATCHelf="$(command -v patchelf || echo "$HOME/.local/bin/patchelf")"
    if [ -n "$ORT_SO" ] && [ -f "$ORT_SO" ] && [ -x "$PATCHelf" ]; then
        python3 - "$ORT_SO" "$PRIVDIR" <<'PYEOF'
import subprocess, os, sys, re, shutil
ort, dest = sys.argv[1], sys.argv[2]
BASE = re.compile(r'^lib(c|m|gcc_s|stdc\+\+|pthread|dl|rt)\.so|^ld-linux')
def needed(p):
    out = subprocess.run(['readelf','-d',p],capture_output=True,text=True).stdout
    return re.findall(r'\(NEEDED\).*?\[(.*?)\]', out)
def find(n):
    for d in ['/usr/lib/x86_64-linux-gnu','/lib/x86_64-linux-gnu','/usr/lib','/usr/lib64']:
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
print(f"[rpm]   已拷贝 {len(seen)} 个依赖子库")
PYEOF
        install -m644 "$ORT_SO" "$PRIVDIR/libdapeng_ort.so.1"
        "$PATCHelf" --set-soname libdapeng_ort.so.1 "$PRIVDIR/libdapeng_ort.so.1"
        "$PATCHelf" --set-rpath "$PRIVDIR" "$PRIVDIR/libdapeng_ort.so.1"
        "$PATCHelf" --replace-needed "$ORT_SONAME" libdapeng_ort.so.1 "$STAGED_ENGINE"
        "$PATCHelf" --set-rpath "$PRIVDIR" "$STAGED_ENGINE"
        # onnxruntime 是 MIT 许可；把发行版 copyright（含各依赖许可说明）放进包满足署名
        if [ -f /usr/share/doc/libonnxruntime1.32/copyright ]; then
            install -m644 /usr/share/doc/libonnxruntime1.32/copyright \
                "$PRIVDIR/onnxruntime-LICENSE" 2>/dev/null || true
        fi
        echo "[rpm]   onnxruntime -> libdapeng_ort.so.1（独立 SONAME），引擎已改指私有库"
    else
        echo "[rpm] 警告: 无法私有打包 onnxruntime（缺库或缺 patchelf），引擎将链接发行版 onnxruntime" >&2
    fi
fi

# Flutter 设置程序（有构建产物就装；没有时 build-rpm.sh 已删掉对应
# %files 条目与 gtk3/ayatana Requires，这里不装即可）。
if [ -x settings-bundle/dapeng_settings ]; then
    mkdir -p "$PRIVDIR/settings" \
        %{buildroot}%{_bindir} \
        %{buildroot}%{_datadir}/applications \
        %{buildroot}%{_datadir}/icons/hicolor/256x256/apps
    cp -a settings-bundle/. "$PRIVDIR/settings/"
    ln -sf "$PRIVDIR/settings/dapeng_settings" %{buildroot}%{_bindir}/dapeng-settings
    install -m644 packaging/linux/dapeng-settings.desktop \
        %{buildroot}%{_datadir}/applications/dapeng-settings.desktop
    install -m644 packaging/linux/icons/dapengime.png \
        %{buildroot}%{_datadir}/icons/hicolor/256x256/apps/dapengime.png
fi

%files
%doc README.md
%license LICENSE
%doc LICENSES/
%{_libexecdir}/ibus-engine-dapeng
%{_datadir}/ibus/component/dapeng.xml
%{_datadir}/dapengime/*
%{_libdir}/dapengime/
%{_bindir}/dapeng-settings
%{_datadir}/applications/dapeng-settings.desktop
%{_datadir}/icons/hicolor/256x256/apps/dapengime.png

%changelog
* Mon Dec 28 2026 Dong Peng <peng.dong.1983@gmail.com> - 0.1.25-1
- 协议改为 GPL-3.0 + 商业授权双重授权，包内附 LICENSE 与 LICENSES/
- 英文词库扩到全量 37 万词；专业词库按需下载 + 启用清单
- 整句嵌英文匹配、多音节英文置顶、勾选词库权重加成
- 与 deb 对齐：编入端侧神经重排（私有打包 onnxruntime + 模型），
  打包 Flutter 设置程序（dapeng-settings + 桌面条目 + 图标）

* Mon Dec 15 2026 Dong Peng <peng.dong.1983@gmail.com> - 0.1.11-1
- 补上声母整句用的 initial.bin；版本号改为跟随仓库根 VERSION 文件

* Mon Nov 30 2026 Dong Peng <peng.dong.1983@gmail.com> - 0.1.0-1
- Initial IBus engine package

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

%description
A Chinese pinyin input method engine for IBus built on the shared
dapengime core. It provides full pinyin, abbreviated pinyin and
bigram-based whole-sentence candidates.

%prep
%setup -q

%build
cd platforms/linux/ibus
export DAPENGIME_VERSION=%{version}
./build.sh

%install
rm -rf %{buildroot}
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

%files
%doc README.md
%license LICENSE
%doc LICENSES/
%{_libexecdir}/ibus-engine-dapeng
%{_datadir}/ibus/component/dapeng.xml
%{_datadir}/dapengime/*

%changelog
* Mon Dec 28 2026 Dong Peng <peng.dong.1983@gmail.com> - 0.1.25-1
- 协议改为 GPL-3.0 + 商业授权双重授权，包内附 LICENSE 与 LICENSES/
- 英文词库扩到全量 37 万词；专业词库按需下载 + 启用清单
- 整句嵌英文匹配、多音节英文置顶、勾选词库权重加成

* Mon Dec 15 2026 Dong Peng <peng.dong.1983@gmail.com> - 0.1.11-1
- 补上声母整句用的 initial.bin；版本号改为跟随仓库根 VERSION 文件

* Mon Nov 30 2026 Dong Peng <peng.dong.1983@gmail.com> - 0.1.0-1
- Initial IBus engine package

# Linux 安装包

把 IBus 引擎、组件描述和词典一起打进系统级安装包。安装位置固定为
`/usr/libexec` 与 `/usr/share`，装好后不再需要设置 `IBUS_COMPONENT_PATH`。

版本号只有一个来源：仓库根目录的 `VERSION` 文件。打包脚本和引擎自身都读它，
需要发新版时改这一个文件即可；也可以临时用参数覆盖。

## DEB（Debian / Ubuntu）

构建依赖：`libibus-1.0-dev`、`libglib2.0-dev`、`dpkg-dev`。

```bash
./packaging/linux/deb/build-deb.sh
# 产物：packaging/linux/deb/dist/dapeng-ime_<VERSION>_amd64.deb

sudo apt install ./packaging/linux/deb/dist/dapeng-ime_<VERSION>_amd64.deb
```

`apt install ./xxx.deb` 会自动补齐 `ibus` 等依赖；只用 `dpkg -i` 时缺依赖需
再执行 `sudo apt -f install`。

## RPM（Fedora / openSUSE 等）

构建依赖：`rpm-build`、`gcc-c++`、`ibus-devel`、`glib2-devel`。
Debian/Ubuntu 上可先 `sudo apt install rpm` 提供 `rpmbuild`。

```bash
sudo dnf install rpm-build gcc-c++ ibus-devel glib2-devel   # Fedora
./packaging/linux/rpm/build-rpm.sh
# 产物：packaging/linux/rpm/dist/dapeng-ime-<VERSION>-1.*.rpm

sudo dnf install ./packaging/linux/rpm/dist/dapeng-ime-<VERSION>-1.*.rpm
```

说明：已在 Debian/Ubuntu 的 `rpm`（rpmbuild 6.x）上验证出包；spec 里关掉了
debuginfo 子包（`%global debug_package %{nil}`），所以不需要 `eu-strip`/elfutils，
也不会去读写 `/var/lib/rpm` 的系统数据库。构建时脚本固定加 `--nodeps`——
spec 的 BuildRequires 写的是 Fedora 包名（`gcc-c++`/`glib2-devel`/`ibus-devel`），
Debian 的 rpm 不认，真正的依赖检查在 `platforms/linux/ibus/build.sh` 里。

## 包内容

```
/usr/libexec/ibus-engine-dapeng
/usr/share/ibus/component/dapeng.xml
/usr/share/dapengime/base.fst
/usr/share/dapengime/keys.bin
/usr/share/dapengime/candidates.bin
/usr/share/dapengime/abbrev.bin
/usr/share/dapengime/initial.bin
/usr/share/dapengime/bigram_seed.bin
/usr/share/dapengime/word_bigram.bin
/usr/share/dapengime/word_trigram.bin
/usr/share/dapengime/emoji.bin
```

词典为 v3 格式（9 个运行时文件共 42 MB）。deb 用 `dpkg-deb -Zxz`、rpm 默认 xz 压缩，
安装包本身已是 LZMA2 压缩，无需再额外打包。  
> 仅当单独分发词典目录时，`tar.xz -9e` 约 18 MB（zip -9 约 23 MB）。

安装后启用：

```bash
ibus-daemon -drx
ibus engine dapeng        # 或在 ibus-setup 中添加「大鹏拼音」
```

卸载时用户词频（`~/.local/share/dapengime/user-ibus.txt`）不会被删除。

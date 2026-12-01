# Linux 安装包

把 IBus 引擎、组件描述和词典一起打进系统级安装包。安装位置固定为
`/usr/libexec` 与 `/usr/share`，装好后不再需要设置 `IBUS_COMPONENT_PATH`。

## DEB（Debian / Ubuntu）

构建依赖：`libibus-1.0-dev`、`libglib2.0-dev`、`dpkg-dev`。

```bash
./packaging/linux/deb/build-deb.sh 0.1.0
# 产物：packaging/linux/deb/dist/dapeng-ime_0.1.0_amd64.deb

sudo apt install ./packaging/linux/deb/dist/dapeng-ime_0.1.0_amd64.deb
```

`apt install ./xxx.deb` 会自动补齐 `ibus` 等依赖；只用 `dpkg -i` 时缺依赖需
再执行 `sudo apt -f install`。

## RPM（Fedora / openSUSE 等）

构建依赖：`rpm-build`、`gcc-c++`、`ibus-devel`、`glib2-devel`。
Debian/Ubuntu 上可先 `sudo apt install rpm` 提供 `rpmbuild`。

```bash
sudo dnf install rpm-build gcc-c++ ibus-devel glib2-devel   # Fedora
./packaging/linux/rpm/build-rpm.sh 0.1.0
# 产物：packaging/linux/rpm/dist/dapeng-ime-0.1.0-1.*.rpm

sudo dnf install ./packaging/linux/rpm/dist/dapeng-ime-0.1.0-1.*.rpm
```

说明：RPM 脚本在本仓库的 Debian 环境里没有 `rpmbuild`，未做实际出包验证；
spec 按 Fedora 的路径与包名编写。

## 包内容

```
/usr/libexec/ibus-engine-dapeng
/usr/share/ibus/component/dapeng.xml
/usr/share/dapengime/base.fst
/usr/share/dapengime/keys.bin
/usr/share/dapengime/candidates.bin
/usr/share/dapengime/abbrev.bin
/usr/share/dapengime/bigram_seed.bin
/usr/share/dapengime/word_bigram.bin
/usr/share/dapengime/emoji.bin
```

安装后启用：

```bash
ibus-daemon -drx
ibus engine dapeng        # 或在 ibus-setup 中添加「大鹏拼音」
```

卸载时用户词频（`~/.local/share/dapengime/user-ibus.txt`）不会被删除。

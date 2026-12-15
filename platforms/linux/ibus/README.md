# 大鹏拼音 · IBus 引擎

用 IBus D-Bus 协议接入的独立输入法前端：不再走 XIM 的按键往返，GTK / Qt /
Chromium / Electron 都通过各自成熟的 IBus 桥接工作，X11 与 Wayland 均可用。
拼音查询、候选、用户词频全部复用仓库 `core` 的 C 接口。

## 功能

- 全拼 / 简拼 / 混拼候选；分层排序 + 用户 bigram 上下文 + 最近使用加权
- 整句组句：多词拼音可完整解码时，用 `ime_query_sentence`（bigram）把整句
  置顶，按一次空格即可上屏，与 Windows TSF 前端一致
- 数字键 `1`–`9` 选词，`←` / `→` 翻页，空格取首选，回车提交原始拼音，
  `Esc` 清空
- 选中即学习，用户词频写入 `~/.local/share/dapengime/user-ibus.txt`
- 表情检索：文本模式输入 `:` 进入，拼音/英文关键词（`weixiao`、`rose`、
  `wx`）匹配，空格或数字上屏；表情不写词库、不混排
- 焦点移出时调用 `ime_break_context`，避免跨窗口污染组句上下文

## 依赖

- 运行时：`ibus-daemon`（本机 1.5.34 已装）、IBus 面板 `ibus-ui-gtk3`
- 构建：`libibus-1.0-dev`、`libglib2.0-dev`（或解包到某个前缀后用
  `DAPENGIME_IBUS_DEV` 指向它）

## 构建与安装

```bash
./build.sh            # 只编译到 build/ibus-engine-dapeng
./build.sh install    # 安装到 ~/.local，无需 root
```

安装内容：

- `~/.local/libexec/ibus-engine-dapeng`
- `~/.local/share/ibus/component/dapeng.xml`

## 启动

IBus 默认不会扫描 `~/.local/share/ibus/component`，需要把用户组件目录加进
`IBUS_COMPONENT_PATH`：
```bash
export IBUS_COMPONENT_PATH="$HOME/.local/share/ibus/component:/usr/share/ibus/component"
ibus-daemon -drx -c disable
ibus engine dapeng
```

- `-x`：同时提供名为 `ibus` 的 XIM 服务，供 X11 下的 Electron/Chromium 使用
- `-c disable`：本机没有默认 config 程序，跳过它避免启动失败
- 面板由 `ibus-ui-gtk3` 提供，负责候选窗

客户端环境：

```bash
export GTK_IM_MODULE=ibus
export QT_IM_MODULE=ibus
export XMODIFIERS="@im=ibus"
```

## 登录自启

已配置为图形登录时由 im-config 启动：

- `~/.xinputrc` → `run_im dapeng-ibus`
- `~/.config/im-config/data/40_dapeng-ibus.rc` → phase 2 启动
  `ibus-daemon -drx -c disable`，并延迟执行 `ibus engine dapeng`
- `~/.xsessionrc` / `~/.profile` 导出 IBus 环境变量

## 按键

- 字母：全拼输入
- 空格：首选上屏；`1`–`9`：选对应候选
- `←` / `→`、`PageUp` / `PageDown`：翻页
- `Enter`：拼音原样上屏；`Esc`：清空
- `Ctrl+Space`：由 IBus 关闭/开启输入法
- `Ctrl` / `Alt` / `Super` 组合键直接交给应用

## 数据

词库目录按以下顺序查找：
`DAPENGIME_DATADIR` → 可执行文件附近的 `data/` → `~/.local/share/dapengime` →
`/usr/share/dapengime`。

用户词频写入 `~/.local/share/dapengime/user-ibus.txt`（可用
`DAPENGIME_USERDICT` 覆盖）。

## 已验证

GTK3 输入框、X11、IBus 1.5.34：

- `nihao` + 空格 → 你好
- `zhongguo` + `1` → 中国
- 0ms 间隔输入 `zhongguorenmin` + 空格 → 中国人民
- `hello` + 回车 → 原样 hello

## 说明

- 本项目只维护 IBus 前端。X11 下的 Electron/Chromium 仍通过 XIM 通信，该
  XIM 由 `ibus-daemon -x` 提供，不属于本项目。
- Wayland 原生应用通过 text-input 协议由合成器转交 IBus，同样可用。

## 打包

DEB / RPM 安装包（含引擎、组件与词典，安装到 `/usr`）：

```bash
./packaging/linux/deb/build-deb.sh
./packaging/linux/rpm/build-rpm.sh
```

版本号默认取仓库根目录的 `VERSION` 文件，也可以传参覆盖（如 `build-deb.sh 0.1.12`）。

详见 `packaging/linux/README.md`。

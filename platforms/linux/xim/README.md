# dapeng-xim —— 独立 XIM 输入法（不依赖 fcitx / ibus）

直接实现 XIM 协议的独立输入法进程，只复用 `core/` 的拼音引擎，
不链接 fcitx5/ibus。适用于 X11 桌面（Cinnamon、XFCE、Xorg 会话等）。

## 功能

- 全拼输入，候选来自 `core` 的 `ime_query_phrase`
- 单击 `Shift` 切换中英文（`Shift` + 字母/快捷键不触发切换）
- 空格 / Tab / 数字键 `1`–`9` 选词，选中后写入用户词频
- `←` / `→`、`PageUp` / `PageDown` 翻页
- `BackSpace` 退格；`Esc` 清空；`Enter` 把原始拼音上屏
- 自己绘制的悬浮候选窗（Xlib + Xft），显示拼音、候选和页码
- 未处理的按键原样交给客户端（英文输入、快捷键不受影响）
- 与 fcitx5 可同时运行（XIM 服务名不同，互不冲突）

## 构建

依赖开发包（Debian/Ubuntu）：

```bash
sudo apt install libx11-dev libxft-dev libfontconfig1-dev \
                 libxcb1-dev libxcb-imdkit-dev
```

然后：

```bash
platforms/linux/xim/build.sh
# 产物: platforms/linux/xim/build/dapeng-xim
```

如果开发头文件不在系统路径，可以解包到任意前缀后指定：

```bash
DAPENGIME_X11_DEV=/path/to/prefix platforms/linux/xim/build.sh
```

## 运行

```bash
./platforms/linux/xim/build/dapeng-xim
```

启动后终端会打印词库路径与服务名。另开一个终端，用环境变量让客户端使用它：

```bash
XMODIFIERS=@im=dapeng GTK_IM_MODULE=xim QT_IM_MODULE=xim gedit
```

也可以把上面三个环境变量写进 `~/.profile`（只影响 X11 会话），全局生效。

## 词库路径

按以下顺序查找 `base.fst` 所在的目录：

1. `$DAPENGIME_DATADIR`
2. 可执行文件附近的 `data/`、`../../../../data/` 等（源码树内直接运行）
3. `~/.local/share/dapengime`
4. `/usr/share/dapengime`

用户词频默认写到 `~/.local/share/dapengime/user-xim.txt`，
可用 `$DAPENGIME_USERDICT` 覆盖。与 fcitx5 版的 `user.txt` 相互独立。

## 环境变量

| 变量 | 说明 |
| --- | --- |
| `DAPENGIME_DATADIR` | 词库目录 |
| `DAPENGIME_USERDICT` | 用户词频文件路径 |
| `DAPENG_XIM_NAME` | XIM 服务名，默认 `dapeng` |

## 已知限制

- **仅 X11**：Wayland 原生会话不适用（可用 XWayland 或改用 fcitx5 版）。
- **GTK4 已移除 XIM 支持**：GTK4 程序（如新版 zenity）无法使用；
  GTK3、Qt5/Qt6、传统 Xlib 程序可用。已用 GTK3 端到端验证。
- 预编辑样式为 `XIMPreeditNothing`：不在输入框内画下划线预编辑，
  拼音和候选统一显示在自绘候选窗里。
- 目前只接全拼；暂未接入全角标点、简拼/混拼候选。

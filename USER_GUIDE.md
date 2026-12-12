# 大鹏输入法 用户手册

版本 0.1.11 · 适用于 Windows / Linux（IBus）/ Android

大鹏输入法是一个**纯本地**的中文拼音输入法：不联网、不登录、不收集数据、没有广告。词典和你的输入习惯都只保存在本机。

这份手册面向普通用户。想了解代码结构、构建方式和数据格式，请看 [README.md](README.md)。

---

## 1. 它适合谁

- 拼音比较标准，希望输入法**安静、轻快、不打扰**的人；
- 在意隐私，不希望输入内容经过云端的人；
- 喜欢全拼、简拼、混拼和整句输入的人。

它**不提供**方言模糊音（例如把 `zh` 当 `z`、`n` 当 `l`）、双拼、九宫格、五笔和手写。打错拼音时会有基于编辑距离的容错，但那只是兜底，不保证一定纠得回来。

Android 端支持**长按空格说话**：语音模型约 30MB，不随安装包分发，第一次长按时下载一次（只从 GitHub 下载模型，不上传任何输入内容），装好后一直复用。设置页可以看到语音包状态、手动下载或删除。

---

## 2. 平台与系统要求

| 平台 | 状态 | 要求 |
|---|---|---|
| Windows | 可用，提供一键安装包 | Windows 10 / 11 64 位 |
| Linux | 可用，IBus 引擎 | `ibus-daemon` 1.5+，无需 root |
| Android | 可用，早期版本 | Android 8.0（API 26）及以上，需自行构建 APK |
| macOS / iOS | 规划中 | 暂不可用 |

---

## 3. 基本输入

### 3.1 支持的拼音打法

| 打法 | 说明 | 例子 |
|---|---|---|
| 全拼 | 完整拼音，词优先于单字 | `nihao` → 你好 |
| 简拼 | 只打声母 | `nh` → 你好、`wsm` → 为什么 |
| 混拼 | 前面全拼、后面声母 | `fenghl` → 风火轮 |
| 整句 | 一次输入整句拼音 | `jintianbangnizuodianshenme` → 今天帮你做点什么 |
| v 代 ü | 和主流输入法一致 | `lv` → 绿、`nve` → 虐 |

多音字按词里的真实读音处理，例如 `chongqing` → 重庆，而不是 `zhongqing`。

### 3.2 选词与翻页

| 操作 | Windows | Linux（IBus） | Android |
|---|---|---|---|
| 选第一个候选 | 空格 | 空格 | 空格或点按候选 |
| 选第 1–9 个 | 数字键 `1`–`9` | 数字键 `1`–`9` | 点按候选 |
| 上一页 / 下一页 | `-` / `=`（可配置） | `←` / `→` | 候选栏左右滑动 |
| 翻页（固定键） | `PageUp` / `PageDown` | `PageUp` / `PageDown` | 无 |
| 切换候选 | `↑` / `↓` | 无 | 点按 |
| 取消本次输入 | `Esc` | `Esc` | 退格删完 |

### 3.3 打错拼音怎么办

默认会尝试纠错：当整串拼音没有被词完整覆盖时，按编辑距离 1→2→3 找回可能的整词，例如 `beijng` → 北京。

需要注意：

- 这不是"方言模糊音"，`zh/z`、`ch/c`、`sh/s`、`n/l`、前后鼻音**不作为等价处理**；
- 有些错误能纠回来，有些不能，取决于距离和词库；
- Windows 上按 `` ` `` 可以手动触发更宽松的整串模糊搜索（编辑距离 ≤3），日常输入不需要按。

### 3.4 中英混输与大小写

不需要切换"中文/英文模式"：

1. 正常输入拼音，选中中文候选；
2. 后面继续打的字母会原样留在输入缓冲里；
3. 按 `回车`，把"已选中文 + 剩余字母"一起上屏，**不会多打一个换行**。

例如选「有」再打 `Wenti` 回车 → `有Wenti`；整串 `HelloWorld` 回车 → `HelloWorld`。

`Shift` 只影响字母大小写，**不会切换语言**。在 Windows 上按住 `Shift` 打出来的就是大写，不会像某些输入法那样跳回中文。

Android 软键盘上有 `Shift` 键：点按切换下一个字母大写，长按切换连续大写（⇪）。

### 3.5 标点

Windows 和 Linux 默认把 `, . ; : ? ! ( ) " '` 转成中文全角标点，引号成对交替；正在输入时按标点，会先把当前候选上屏，再接标点。

可以在 `config.json` 里用 `fullwidth_punct` 关闭全角转换。

Android 目前软键盘上只提供 `，` 和 `。` 两个标点键。

### 3.6 记忆与自动成词

- 你选过的词会自动记住并靠前；
- 同一个输入里连续选两个字（2–4 字）会自动组成新词记住；
- 例如词库里只有「武凯 / 吴恺」，你先选「五」再选「开」，下次打 `wukai` 第一位就是「五开」。

所有学习都只写在本机。

### 3.7 表情输入（Linux IBus）

在文本输入模式下键入 `:`（英文冒号）进入表情检索：

- 输入拼音或英文关键词，如 `weixiao`、`rose`、`wx`；
- 空格取首个，数字键 `1`–`9` 选词，`←`/`→` 或 `PageUp`/`PageDown` 翻页；
- `Esc` 退出，选中后自动回到普通输入；
- 表情不会写入用户词库，也不会和普通文字候选混排。

数据来自 Unicode CLDR，内置约 3800 个表情；Windows / Android 前端后续接入同一套 core 接口。

---

## 4. Windows

### 4.1 安装

1. 拿到完整的发布目录（`ime_setup.exe`、`ime_tsf.dll` 和词典文件必须放在一起，不要只拷 DLL）；
2. 双击 `ime_setup.exe`，按提示允许管理员权限，选择安装；
3. 安装完成后**注销并重新登录**（或重启）；
4. 打开：设置 → 时间和语言 → 语言和区域 → 中文（简体，中国）→ 语言选项 → 键盘 → 添加键盘 → **大鹏输入法**；
5. 用 `Win + 空格` 或任务栏输入法图标切换到「大鹏输入法」。

### 4.2 托盘菜单

任务栏通知区域有蓝底白「大」图标（常驻可见区）：

- **配置**：打开设置程序；
- **打开配置目录**：打开 `%LOCALAPPDATA%\DapengIme\`；
- **开机自动启动**：勾选后登录即启动托盘；
- **关于 / 退出**。

如果提示找不到配置程序，可以直接编辑配置目录里的 `config.json`，效果相同。

### 4.3 卸载

- 设置 → 应用 → 已安装的应用 → 大鹏输入法 → 卸载；或
- 再次运行 `ime_setup.exe`，选择卸载。

卸载会移除输入法注册、文件和托盘自启项。完成后建议注销一次。

---

## 5. Linux（IBus）

Linux 入口是 IBus 引擎，源码在 `platforms/linux/ibus/`，安装不需要 root。

### 5.1 安装依赖

Debian / Ubuntu：

```bash
sudo apt install ibus libibus-1.0-dev libglib2.0-dev
```

### 5.2 编译安装

```bash
cd platforms/linux/ibus
./build.sh install      # 安装到 ~/.local，无需 sudo
```

安装内容：

- `~/.local/libexec/ibus-engine-dapeng`
- `~/.local/share/ibus/component/dapeng.xml`

### 5.3 启动与启用

IBus 默认不扫描 `~/.local/share/ibus/component`，需要把用户目录加进 `IBUS_COMPONENT_PATH`：

```bash
export IBUS_COMPONENT_PATH="$HOME/.local/share/ibus/component:/usr/share/ibus/component"
ibus-daemon -drx -c disable
ibus engine dapeng
```

客户端使用 IBus：

```bash
export GTK_IM_MODULE=ibus
export QT_IM_MODULE=ibus
export XMODIFIERS="@im=ibus"
```

`-x` 会同时提供 IBus 自带的 XIM 服务，供 X11 下的 Electron/Chromium 使用。
更完整的说明见 `platforms/linux/ibus/README.md`。

### 5.4 配置

候选窗方向由 IBus 面板管理：

```bash
gsettings set org.freedesktop.ibus.panel lookup-table-orientation 0   # 0 横向，1 纵向
```

词典目录按 `DAPENGIME_DATADIR` → 可执行文件附近 `data/` → `~/.local/share/dapengime`
→ `/usr/share/dapengime` 查找；用户词频写入
`~/.local/share/dapengime/user-ibus.txt`。

### 5.5 卸载

```bash
rm -f ~/.local/libexec/ibus-engine-dapeng
rm -f ~/.local/share/ibus/component/dapeng.xml
```

删除后重启 `ibus-daemon` 即可。

---

## 6. Android

### 6.1 构建与安装

Android 端目前需要自己构建：

1. 安装 Android Studio、Android SDK 34、NDK 和 JDK 17；
2. 用 Android Studio 打开 `platforms/android`，等待 Gradle 同步；
3. Build → Build APK(s)，或使用本机 Gradle 执行 `assembleDebug`；
4. 通过 `adb install` 或文件管理器安装 APK（需要允许安装未知来源应用）。

安装后**桌面不会出现图标**，这是正常的：输入法只需要在系统设置里启用。

### 6.2 启用

不同厂商路径略有差异，一般是：

设置 → 系统 → 语言和输入法 → 屏幕键盘 / 虚拟键盘 → 管理键盘 → 打开「大鹏拼音」；
然后在输入框弹出的键盘切换按钮里选择「大鹏拼音」。

Android 13 及以上：设置 → 系统 → 键盘 → 屏幕键盘 → 管理键盘。

第一次使用时，会把约 70 MB 词典解压到应用私有目录，候选栏会显示「词库初始化中…」，请稍等。之后启动直接使用，不再重复解压。

### 6.3 Android 端的使用差异

- 只有 QWERTY 布局，没有九宫格；
- 候选栏左右滑动，没有翻页键和数字选词；
- 标点键只有 `，` 和 `。`；
- `Shift` 点按下一个字母大写，长按连续大写；
- 有组合内容时按 `回车` 只上屏，不额外换行；
- 暂时没有图形设置页，候选数量等参数固定。

### 6.4 卸载

设置 → 应用 → 大鹏输入法 → 卸载。卸载会同时清除词典副本和用户词库。

---

## 7. 设置（config.json）

Windows 和 Linux 共用一个配置文件，格式相同：

```json
{
  "version": 1,
  "candidates_per_page": 9,
  "page_prev_keys": ["Minus"],
  "page_next_keys": ["Equal"],
  "fullwidth_punct": true
}
```

| 字段 | 说明 |
|---|---|
| `candidates_per_page` | 每页候选数，3–9，默认 9 |
| `page_prev_keys` / `page_next_keys` | 翻页键的中性键名，默认 `Minus`（`-`）/ `Equal`（`=`）。可选 `LeftBracket` / `RightBracket`、`Comma` / `Period`、`LeftArrow` / `RightArrow` |
| `fullwidth_punct` | 是否把英文标点转成中文全角标点，默认 `true` |

配置文件位置：

| 平台 | 路径 |
|---|---|
| Windows | `%LOCALAPPDATA%\DapengIme\config.json` |
| Linux | `$XDG_DATA_HOME/dapengime/config.json`，回退 `~/.local/share/dapengime/config.json` |

文件缺失、字段缺失或 JSON 写错时，会自动使用默认值，不会导致输入法无法启动。修改后重新激活输入法生效。

Android 端目前不读取该配置文件。

---

## 8. 数据、备份与隐私

### 8.1 用户词库位置

| 平台 | 位置 |
|---|---|
| Windows | `%LOCALAPPDATA%\DapengIme\`（`user.txt` 增量日志，`user.dat` 快照） |
| Linux | `$XDG_DATA_HOME/dapengime/` 或 `~/.local/share/dapengime/` |
| Android | 应用私有目录，只能通过系统「清除数据」管理 |

### 8.2 备份与重置

- **备份**：先退出输入法（Windows 托盘 → 退出；Linux 注销或结束 `ibus-daemon`），再复制用户词库（Windows/Android 为 `user.dat`/`user.txt`，Linux IBus 为 `~/.local/share/dapengime/user-ibus.txt`）。
- **重置**：同样先退出输入法，删除 `user.dat` 和 `user.txt`，下次启动会重新学习。
- **Android**：设置 → 应用 → 大鹏输入法 → 存储 → 清除数据（会同时删除词典副本，下次使用会重新解压）。

### 8.3 隐私

- 程序没有网络模块，Android 版也没有申请联网权限；
- 不登录、不联网、不上传任何输入内容；
- 词典以只读方式映射到内存，用户词库只写本机文件。

---

## 9. 常见问题

**安装后在语言列表里找不到大鹏输入法**

先注销并重新登录。Windows 11 的路径是：设置 → 时间和语言 → 语言和区域 → 中文（简体，中国）→ 语言选项 → 键盘 → 添加键盘。

**能打字母，但一个候选都没有**

通常是词典文件缺失或和 DLL 不在同一目录。重新运行安装程序，或确认 `base.fst`、`keys.bin`、`candidates.bin`、`abbrev.bin`、`initial.bin` 与 `ime_tsf.dll` 在同一目录。

**我打 `zh` 总被当成 `z`，能开模糊音吗**

不能。大鹏不提供方言模糊音，需要按标准拼音输入。打错时可能被编辑距离纠错救回来，但不是等价规则。

**候选顺序和我以前用的输入法不一样**

输入法会逐渐学习你的选词。想恢复默认，按 8.2 重置用户词库。

**Linux 的 IBus 里看不到大鹏**

确认已执行 `platforms/linux/ibus/build.sh install`，并且启动 `ibus-daemon` 时设置了 `IBUS_COMPONENT_PATH`（包含 `~/.local/share/ibus/component`）。用 `ibus list-engine | grep dapeng` 检查是否注册；仍不行就重启 `ibus-daemon`，并在新启动的应用里重试。

**Android 第一次使用很慢**

正在解压约 70 MB 词典，只需一次。完成后启动是毫秒级。

**Android 键盘列表里没有大鹏拼音**

确认已在「管理键盘」里打开开关，部分系统还需要在输入法选择器里手动切换一次。

---

## 10. 已知限制

- 不提供双拼、九宫格、五笔、笔画、手写；
- 语音输入只在 Android 端提供，且首次使用需要联网下载语音包（约 30MB）；
- 不提供云端候选、热词更新、账号同步和细胞词库；
- 不提供方言模糊音；
- 整句组句基于本地词频和 bigram，没有大规模神经语言模型，长句仍可能需要手动改选；
- Android 端是早期版本：仅 QWERTY、标点较少、没有图形设置页；
- macOS 和 iOS 尚未提供。

---

遇到问题或有建议，欢迎在项目仓库提交 Issue。

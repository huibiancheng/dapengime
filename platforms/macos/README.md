# 大鹏输入法 macOS 版（IMK）

使用 InputMethodKit 的原生输入法外壳，复用同一套 `core` C ABI。当前状态：**源码与构建脚本已提供，尚未在真机编译验证。**

## 环境要求

- macOS 11 及以上
- Xcode Command Line Tools：`xcode-select --install`
- 仓库内已有 `data/` 下九个运行时文件（`base.fst`、`keys.bin`、`candidates.bin`、`abbrev.bin`、`initial.bin`、`bigram_seed.bin`、`word_bigram.bin`、`word_trigram.bin`、`emoji.bin`）

## 构建

```bash
cd platforms/macos
./build.sh
```

产物：`platforms/macos/build/DapengIME.app`，词典会复制到 `Contents/Resources/data/`。

脚本做三件事：

1. `clang++` 编译 `main.mm`、`DapengInputController.mm` 和 `core/src/*.cpp`；
2. 写入 `Info.plist`，复制六个词库文件；
3. ad-hoc 签名（本机自用；分发需要 Apple 开发者证书）。

## 安装

```bash
./install.sh
```

然后：

1. 注销并重新登录（让系统重新扫描输入法）；
2. 系统设置 → 键盘 → 输入法 → `+`；
3. 选「中文（简体）」下的「大鹏输入法 / Dapeng」；
4. 用 `Ctrl+Space` 切换到它。

用户词库写入：

```
~/Library/Application Support/dapengime/user-macos.txt
```

## 已实现的行为

- 全拼 / 简拼 / 混拼输入，候选来自 `ime_query_phrase`
- 整句候选置顶，调用 `ime_query_sentence`
- 空格选首个、`1`–`9` 选词、`←`/`→` 或 `PageUp`/`PageDown` 翻页
- `Tab` 逐字上屏、回车原样上屏、`Esc` 取消
- 表情：文本模式输入英文冒号进入检索，空格/数字上屏，`Esc` 退出
- 选词学习写入本地用户词库；表情不写词库
- 候选窗使用 `IMKCandidates`，点击候选可上屏

## 已知限制

- **尚未编译验证**：代码按 IMK 标准 API 编写，首次构建可能需要小幅修正（例如 Info.plist 字段、候选面板 API）；
- 没有自定义候选窗皮肤，使用系统 `IMKCandidates` 面板；
- 没有实现系统级输入法切换（由 macOS 的 `Ctrl+Space` 负责）；
- 未处理全角标点自动转换；
- 分发需要开发者证书与公证（notarization），当前脚本只做 ad-hoc 签名。

## 排障

```bash
# 查看输入法进程日志
log stream --predicate 'process == "DapengIME"' --level debug

# 重新加载
killall DapengIME

# 检查是否被系统识别
ls ~/Library/Input\ Methods/
```

如果「输入法」列表里没有出现，通常是：

- 没有注销重登；
- `Info.plist` 的 `InputMethodConnectionName` 与 `InputMethodServerControllerClass` 不匹配；
- app 没有放到 `~/Library/Input Methods/` 下。

## 卸载

```bash
rm -rf ~/Library/Input\ Methods/DapengIME.app
rm -rf ~/Library/Application\ Support/dapengime
```

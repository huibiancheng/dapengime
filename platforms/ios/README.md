# 大鹏输入法 · iOS 键盘扩展

把同一份 C++ 核心（`core/`）接到 iOS 自定义键盘上：宿主 App 只做启用引导，真正的输入逻辑在
`DapengKeyboard` 扩展里，Swift 通过 ObjC++ 桥调用 `ime_core.h`。

> 状态：源码已生成，**尚未在 iOS 真机 / Xcode 中编译验证**。第一次跑通需要你在 Mac 上按下面
> 步骤生成工程、配置签名。

## 目录

```
platforms/ios/
├── project.yml                        # XcodeGen 工程描述（两个 target）
├── prepare_data.sh                    # 复制核心词库到扩展资源目录
├── Shared/
│   ├── DapengBridge.h                 # Swift 可见的 ObjC 接口
│   └── DapengBridge.mm                # ObjC++ 桥：线程安全地包住 ime_core
├── DapengKeyboard/                    # 键盘扩展
│   ├── KeyboardViewController.swift   # QWERTY / 候选条 / 中英 / 表情 / 翻页
│   ├── DapengKeyboard-Bridging-Header.h
│   ├── Info.plist                     # NSExtension: com.apple.keyboard-service
│   └── DapengKeyboard.entitlements    # App Group
├── HostApp/                           # 宿主 App（SwiftUI）
│   ├── DapengIMEApp.swift
│   ├── ContentView.swift
│   ├── Info.plist
│   └── DapengIME.entitlements
└── Resources/Data/                    # 由 prepare_data.sh 生成（不入库）
```

## 构建

1. 安装 XcodeGen（任选其一）：

   ```bash
   brew install xcodegen
   # 或
   mint install yonaskolb/XcodeGen
   ```

2. 复制词库（默认集约 33 MB，不含简拼索引）：

   ```bash
   cd platforms/ios
   ./prepare_data.sh
   ```

   需要简拼（`nh` → 你好）和声母整句（`wsm` → 为什么）时用
   `./prepare_data.sh --full`，会再加 `abbrev.bin`、`initial.bin`、
   `bigram_seed.bin`、`word_bigram.bin` 和 `word_trigram.bin`（约 42 MB），真机内存吃紧时请退回默认集。

3. 生成工程：

   ```bash
   xcodegen generate
   open DapengIME.xcodeproj
   ```

4. 在 Xcode 里配置签名：

   - 选中 `DapengIME` 与 `DapengKeyboard` 两个 target，都设置同一个 **Team**；
   - 如果不能用付费账号，请把两个 target 的 Bundle Identifier 改成自己的唯一值
     （如 `com.yourname.dapeng` / `com.yourname.dapeng.keyboard`）；
   - App Group 也要改成自己的（`group.com.yourname.dapeng`），同时改三处：
     `project.yml` 不需要动，改两个 `.entitlements`、`KeyboardViewController.swift`
     里的 `group.org.dapeng.inputmethod` 字符串；
   - 免费个人账号若无法启用 App Group，可以删掉两个 entitlements 文件并清空
     `CODE_SIGN_ENTITLEMENTS`：键盘会退化为把用户词库写在扩展自己的沙盒里，
     输入功能不受影响，只是宿主 App 读不到词库。

5. 选真机运行 `DapengIME`（模拟器也能跑，但键盘扩展在模拟器上行为不完整，建议真机）。

## 启用键盘

1. 设置 → 通用 → 键盘 → 键盘 → 添加新键盘 → 大鹏输入法；
2. 不需要开启「允许完全访问」——核心完全离线，用户词频写在扩展或 App Group 容器里；
3. 任意输入框里长按地球键切换到「大鹏输入法」；
4. 宿主 App 里自带一个 TextEditor，可以直接试打 `nihao`。

## 输入行为

| 操作 | 行为 |
|---|---|
| 字母 | 拼音 buffer，实时查候选；整句候选（≥4 字母）置顶 |
| 空格 | 上屏当前页第一个候选；没有候选时原样上屏拼音 |
| 点候选 | 上屏并学词（`pinyin_len` 为负的候选只上屏不学） |
| ⌫ | buffer 非空时删一个字母，否则删宿主文本 |
| 中 / 英 | 切换拼音与直接英文输入 |
| 123 / ABC | 字母页与数字符号页；中文模式下标点自动转全角 |
| 😊 | 进入表情检索，输入 `weixiao` / `meigui` 等关键词，空格上屏 |
| ‹ › | 候选翻页（每页 9 条） |
| 🌐 | 切换系统输入法（`advanceToNextInputMode`） |
| ⏎ | 有组合时先上屏拼音，否则换行 |

## 内存与词库

iOS 键盘扩展被系统限制在约 50~60 MB 驻留内存，超限会被 jetsam 直接杀掉。
核心对 FST / 候选块 / 用户词库都用 `mmap` 只读加载，实际驻留随访问页增长，
但仍建议：

- 默认只用 `prepare_data.sh` 的四个文件（约 33 MB）；
- 真机出现「键盘闪退 / 变回系统键盘」时，先去掉 `emoji.bin` 再试；
- 后续如果要做 App Store 版本，建议用 `tools/` 里的构建脚本裁一份更小的 iOS 专用词典，
  而不是把桌面全量词库塞进扩展。

## 已知限制（第一版）

- 没有长按输入符号、滑动输入、自动大写、联想短语；
- 候选条最多展示 9 条一页，靠 ‹ › 翻页，没有手势翻页；
- 键盘高度固定（竖屏 248pt / 横屏 222pt），没有适配 iPad 分体键盘和浮动键盘；
- 用户词频文件在 `App Group/Library/Application Support/user-ios.txt`，
  与桌面端的词库格式相同，可以拷回电脑继续用。

## 排障

- **键盘列表里没有「大鹏输入法」**：确认 `DapengKeyboard` 扩展已嵌入宿主 App
  （Xcode → DapengIME → Build Phases → Embed App Extensions），并重新安装 App；
- **切换后立刻跳回系统键盘**：多半是扩展启动即被杀，先看 Xcode 的
  `DapengKeyboard` scheme 日志；最常见原因是词库没复制（`prepare_data.sh`）或内存超限；
- **能切出来但打拼音没候选**：检查扩展 bundle 里是否有 `Data/base.fst`，
  以及 Xcode 控制台里 `[dapeng]` 开头的日志。

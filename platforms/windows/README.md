# Windows TSF 外壳

Windows 输入法通过 **TSF (Text Services Framework)** 接入。核心是一个 in-proc COM DLL，被加载到每个使用 TSF 的进程里。

## 已实现

`tsf_ime.cpp` 是一个可编译、可注册的 TSF 输入法原型：

| 功能 | 实现 |
|---|---|
| 输入法主入口 | `ITfTextInputProcessor::Activate/Deactivate` |
| 键盘拦截 | `ITfKeyEventSink`（OnTestKeyDown / OnKeyDown / OnKeyUp） |
| 预编辑串 | `ITfComposition` + `ITfContextComposition::StartComposition` |
| 合成终止 | `ITfCompositionSink::OnCompositionTerminated` |
| 候选窗口 | GDI 自绘 `WS_EX_NOACTIVATE` popup；DP 切成最少段、按字数匹配（拼音不必完整），先列该段同字数词再追加单字，空格直选第一个并继续剩余拼音，Tab 强制逐字，回车原样上屏已选字+剩余拼音，Esc 取消 |
| 词典访问 | 直接调用 `core/` 的 C ABI（`ime_open/query/learn/close`） |
| COM 导出 | `DllGetClassObject` / `DllCanUnloadNow` / `DllRegisterServer` / `DllUnregisterServer` |
| TSF 注册 | `ITfInputProcessorProfiles::Register/AddLanguageProfile/EnableLanguageProfile` + `ITfCategoryMgr::RegisterCategory` |
| 语言栏菜单 | `ITfLangBarItemButton` + `ITfMenu`：右键任务栏"中"图标弹「配置/打开配置目录/关于」 |

没有实现 `ITfThreadMgrEventSink` / `ITfTextEditSink` / `ITfCandidateListUIElement`：当前原型用自绘窗口代替 TSF 候选 UI，焦点丢失时只隐藏候选窗，不主动取消 composition。这些不影响基本打字，但属于后续需要补齐的健壮性特性。

## 构建

本机已有 WinLibs MinGW-w64（不需要 MSVC）：

```bat
cd ime\platforms\windows
build_ts.bat
```

输出两个目录：

**`release/` — 一键发布包（给用户用）**：

- `ime_setup.exe` — 安装/卸载程序（双击显示菜单，或带 `/install`、`/uninstall` 参数）
- `ime_tsf.dll` — 输入法 COM 组件，全静态链接，只依赖系统 DLL
- `base.fst`、`keys.bin`、`candidates.bin` — 词典，必须与 DLL 同目录
- `install.bat` / `uninstall.bat` — 命令行快捷方式

**`build/` — 开发验证用**：

- `ime_tsf.dll`、`test_tsf.exe`（COM 冒烟测试）、`test_setup.exe`（安装器逻辑回归测试）

## 验证

```bat
build\test_tsf.exe build\ime_tsf.dll
```

当前输出（全部 `S_OK`）：

```
DllGetClassObject                hr=0x00000000 OK
CreateInstance                   hr=0x00000000 OK
QI ITfTextInputProcessor         hr=0x00000000 OK
QI ITfKeyEventSink               hr=0x00000000 OK
QI ITfCompositionSink            hr=0x00000000 OK
DllCanUnloadNow (expect S_OK)    hr=0x00000000 OK
```

安装器逻辑回归测试（不碰系统输入法）：

```bat
build\test_setup.exe
```

这只是 COM / 安装逻辑验证，**不会注册系统输入法**。实际打字验证需要运行 `release\ime_setup.exe`，注销重登后在语言设置里添加"大鹏输入法 / dapeng"。

## 安装与卸载（图形向导）

输入法正式名称：**大鹏输入法**（中文系统）/ **dapeng**（英文系统）。把整个 `release/` 目录交给用户，然后：

- **双击 `ime_setup.exe`** → 弹出图形安装向导，自动弹 UAC
  - 欢迎页：选择「安装」或「卸载」
  - 路径页：显示/浏览安装目录（默认 `%ProgramFiles%\DapengIme\`）
  - 确认页：列出将执行的操作
  - 进度页：进度条
  - 完成页：提示注销重登
- 或运行 `release\install.bat` / `release\uninstall.bat`（静默命令行）
- 或命令行 `ime_setup.exe /install` / `/uninstall` / `/dryrun`（只打印不改动）

### 安装做了什么

1. 自动检测管理员权限，不是则通过 `ShellExecute(runas)` 弹 UAC 重启自己
2. 把 `ime_tsf.dll` + 三份词典 + 卸载器自身复制到安装目录（默认 `%ProgramFiles%\DapengIme\`）
3. 调用 DLL 的 `DllRegisterServer` 注册 TSF：
   - `HKCR\CLSID\{7A9E2C34-5B6D-4E8F-9A12-3C4D5E6F7081}\InprocServer32`
   - TSF 语言 profile（简体中文 0x0804，显示名"大鹏输入法"/"dapeng"）
   - TSF 类别：键盘 TIP、CATEGORY_OF_TIP、沉浸式支持、托盘支持、UIElement 能力
4. 写 `HKLM\...\Uninstall\DapengIme`，因此会出现在 Windows「设置 → 应用 → 已安装的应用」里
5. 自动清理早期版本因路径 bug 遗留在 Program Files 根目录的 `LocalPinyin*.xxx` 文件

### 卸载做了什么（干净卸载）

1. 从注册表读回安装目录
2. **先注销 TSF**（在 DLL 还在时调用 `DllUnregisterServer`）— 补上了之前漏掉的 `UnregisterCategory` 5 个类别，并关闭语言 profile 启用状态
3. 删除所有 DLL、词典；用户词频需手动删 `%LOCALAPPDATA%\DapengIme\`
4. 若文件被占用（输入法正在运行）则标记重启后删除（`MOVEFILE_DELAY_UNTIL_REBOOT`），保证最终干净
5. 删除 `HKCU\Software\Microsoft\CTF` 下按 CLSID 缓存的 TSF 残留
6. 删除 Uninstall 注册表项，并清理早期版本遗留文件

**不会**删除 `release/` 里的原始安装包，也不会动系统其它输入法。

### 早期版本路径 bug（已修复）

第一版 `DefaultInstallDir()` 忘了在目录末尾加 `\`，导致文件被拼成 `C:\Program Files\LocalPinyinbase.fst` 这种错误名字散落在 Program Files 根目录，而 `LocalPinyin\` 目录是空的。新版安装包在安装/卸载时会自动调用 `CleanupLegacy()` 清掉这些残留，无需手动处理。

## 交互设计

```
按键 a-z → 构造拼音串 → RequestEditSession(OP_START/OP_UPDATE)
         → composition 显示"已选字 + 剩余拼音" → ime_query_phrase() → GDI 候选窗
           （"匹配"按字数算，不要求拼音完全相等：went 也能匹配 问题/问陶；
             用 DP 把整串切成最少的段、每段都对应同字数的词，取第一段做候选：
               qiyoucili → 岂有此理（整串 1 段）
               youwenti  → 有问题   （整串 1 段；无整词时退到 有|问题）
               haibushi  → 海|不是  （2 段，胜过 海捕|是）
             每个候选带 pinyin_len 表示消耗的拼音数）

空格 → 提交当前高亮的候选（未翻页时即第一个），消耗 pinyin_len 个字符；
       翻页后高亮落在该页首格，所以"翻页 + 空格"提交的是当前页第一个；
       剩余拼音继续按"字数匹配优先"查询（如 youwenti → 有 → 问题）
Tab  → 强制显示首音节单字；选完一个字后自动回到词组优先流程
数字 1-9 → 选中候选 → ime_learn() → RequestEditSession(OP_COMMIT/UPDATE)
回车 → 把"已选中文 + 剩余拼音"原样上屏（如"有wenti"），方便直接打英文
Back → 回退上次选中的词，把消耗的拼音还回来
翻页 → 默认 - / =（可在设置页改成 [ ]、, .、← →），PageUp / PageDown 始终可用；
       也可以直接点候选窗右侧的 ◀ ▶ 箭头
       （右侧显示 "3/10" 表示共 10 页，当前第 3 页；到边界时箭头灰显）
       每页候选数默认 9，可在设置页改成 3-9，候选窗宽度和页码分母跟着变
`    → 切换模糊搜索（编辑距离 ≤ 3）：ninap → 你好、zhogwen → 中文；
       选完一个词后自动退出模糊模式；整串无法切分出合法音节时也会自动兜底

Esc / 焦点丢失 → RequestEditSession(OP_CANCEL) → SetText("") → EndComposition
```

## 用户配置

`%LOCALAPPDATA%\DapengIme\config.json`，由 Flutter 设置页（`apps/settings`）写入，
TSF 外壳在 `Activate()` 和 `OnSetFocus(TRUE)` 时读取——改完设置切回编辑窗口就生效。

```json
{ "version": 1, "candidates_per_page": 9, "page_prev_keys": ["Minus"], "page_next_keys": ["Equal"] }
```

| 字段 | 含义 |
|---|---|
| `candidates_per_page` | 每页候选数，3-9（数字键 1-9 上限），越界自动夹取 |
| `page_prev_keys` / `page_next_keys` | 翻页键的**中性键名**数组，不是虚拟键码 |

键名 → 虚拟键码的映射在 `tsf_ime.cpp` 的 `VkOfKeyName()`：
`Minus`→`-`、`Equal`→`=`、`LeftBracket`/`RightBracket`→`[`/`]`、`Comma`/`Period`→`,`/`.`、
`LeftArrow`/`RightArrow`→`←`/`→`、`PageUp`/`PageDown`。文件不存在或写坏了都按默认值跑。

构建设置页：装好 Visual Studio 的「使用 C++ 的桌面开发」工作负载后，
在 `apps/settings/` 下执行 `build_windows.bat`，产物会复制到 `release/settings/`。

用户词频写在 `%LOCALAPPDATA%\DapengIme\` 下，由双数组 Trie（DAT）承载：

- `user.dat`：快照，`[header][DatUnit×cap][Entry×n][词池]`，加载后直接可用
- `user.txt`：WAL，每行 `拼音<TAB>词<TAB>次数`，沿用旧格式
- 启动时「快照 + 重放 WAL」；累积 2000 条日志后自动整理成新快照并清空 WAL
- 改权重只改 `Entry.count` 一个 float，O(1)，不需要重建结构

没有网络、账号、遥测。

## 任务栏里看不到大鹏输入法

**症状**：在「设置 → 时间和语言 → 语言」里删掉微软拼音（或其他输入法）之后，
任务栏右下角的输入法指示器消失，也切不出大鹏输入法。重装一遍看起来"装成功了"，
但任务栏依旧没有。

**原因**：删除输入法时 Windows 会重建用户输入法配置，顺带做两件破坏性的事：

1. 清空 `HKCU\Software\Microsoft\CTF\TIP\` 下**所有**输入法的每用户启用记录——
   本输入法的 `Enable` 一并丢失，TSF 于是认为它"注册过但没有启用"；
2. 把 `HKCU\Software\Microsoft\CTF\LangBar\ShowStatus` 置 0，直接隐藏输入指示器。

两件事叠加，任务栏就整片空白。此时 `HKLM\SOFTWARE\Microsoft\CTF\TIP\{7A9E2C34-…}`
里的 profile 注册其实完好无损，所以"装成功但看不见"是最典型的表现。

**修复**：双击 `platforms\windows\repair_ime_display.bat`。它只改 HKCU，
不需要管理员权限：补回 `Enable=1`、`ShowStatus=1`，然后重启 ctfmon。
如果任务栏仍未恢复，先看下一节的"只剩一个输入法"，再考虑注销重登。

**已内置自愈**：`RegisterTsf()`（安装/自注册时）和 `CTsfTextService::Activate()`
（每次激活时）都会调用 `EnsureUserProfileEnabled()`，发现这两处被改坏就补回，
值正确时不写盘。所以装上带自愈的版本之后，再删别的输入法也不会复发。

**自查**（两个值都应为 1）：

```powershell
reg query "HKCU\Software\Microsoft\CTF\LangBar" /v ShowStatus
reg query "HKCU\Software\Microsoft\CTF\TIP\{7A9E2C34-5B6D-4E8F-9A12-3C4D5E6F7081}\LanguageProfile\0x00000804\{8B1F4D62-7C3A-4E59-B0D1-6F2A3C4D5E90}" /v Enable
```

如果这两个值都已经是 1、任务栏却还是空的，那多半不是注册表被改坏，
而是**系统里只剩一个输入法**——见下一节。

## 切换输入法 / 热键按了没反应

**症状**：Win+Space、Ctrl+Shift、Alt+Shift 全都没反应，任务栏右下角也看不到输入法指示器，
但输入法其实已经装好、能打字。

**原因**：Windows 的"切换输入法"是**在一个列表里的多个输入法之间轮换**，
列表来源是 `HKCU\Control Panel\International\User Profile\<语言>`。
删掉微软拼音后，简体中文下只剩大鹏输入法**一个**条目，于是：

1. 热键没有第二个目标可切，系统直接忽略按键；
2. 输入指示器没有"可切换状态"可表达，干脆不显示。

所以这不是装没装上的问题，而是"只有一个输入法"在 Windows 里等于隐形。
（`ShowStatus=1`、profile `Enable=1` 都只能让它"存在"，不能让它"显示"。）

**确认**（`InputMethodTips` 只有 1 条就是本症）：

```powershell
Get-WinUserLanguageList | ForEach-Object { $_.LanguageTag; $_.InputMethodTips }
```

**修复**：给中文加一个"美式键盘"作为第二输入法（打英文、输密码用，不干扰中文候选）：

```powershell
$l  = Get-WinUserLanguageList
$zh = $l | Where-Object { $_.LanguageTag -eq 'zh-Hans-CN' }
if ($zh.InputMethodTips -notcontains '0409:00000409') {
    $zh.InputMethodTips.Add('0409:00000409')
    Set-WinUserLanguageList $l -Force
}
```

等价的鼠标路径：设置 → 时间和语言 → 语言和区域 → 中文(简体，中国) → `…` → 添加键盘 → 美式键盘。
加完立刻生效：Win+Space 弹出列表、任务栏显示"中/英"指示器。

**常用热键**：

| 热键 | 作用 |
|---|---|
| Win+Space | 输入法列表，按住 Win 连按 Space 轮换（只有一个输入法时无效） |
| Ctrl+Shift | 在输入语言之间切换（同一语言内多个键盘时也用它） |
| Alt+Shift | 切换键盘布局，Win11 多数情况与 Ctrl+Shift 等价 |
| Win+Space → 方向键 | 列表打开后可用方向键选，Enter 确认 |

改热键：设置 → 时间和语言 → 输入 → 高级键盘设置 → 输入语言热键。

**关于中文/英文模式**：大鹏输入法目前**没有内部中英模式**（没有微软拼音那种 Shift 切换），
要打英文就 Win+Space 切到美式键盘；在中文候选状态下按 `Enter` 也能把
"已选中文 + 剩余拼音"原样上屏（例如选"有"再打 `wenti` 回车 → `有wenti`）。

**撤销**：设置里删掉"美式键盘"，或 `$zh.InputMethodTips.Remove('0409:00000409')` 后重新 `Set-WinUserLanguageList`。

## 右键图标 → 配置

任务栏那个"中"字图标（Win11 的输入指示器）右键会弹菜单，现在里面有：

```
配置(S)…
打开配置目录(O)
关于大鹏输入法(A)
```

左键点图标也直接打开配置。实现集中在 `langbar_item.cpp` / `langbar_item.h`。

**必须知道的一条 SDK 规则**：从 Windows 8 起，`TF_LANGBARITEMINFO.guidItem` 必须是
`GUID_LBI_INPUTMODE`（`{2C77A81E-41CC-4178-A3A7-5F8A987568E6}`），
语言栏**只显示这一个**项，别的 GUID 会被忽略、`AddItem` 直接失败。
所以本输入法拿这个 GUID 当"自己的图标"，天然替换掉系统那个中/英字的默认菜单。
样式用 `TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY`（与微软 TSF 示例一致）。

**「配置」启动哪个程序**：`dapeng_settings.exe`（`apps/settings` 那个 Flutter 设置页），
按下面顺序找，找到第一个就 `ShellExecute("open")`：

1. 环境变量 `DAPENG_SETTINGS_EXE` 指向的路径（调试用）
2. DLL 同目录 `dapeng_settings.exe`
3. DLL 同目录 `settings\dapeng_settings.exe`
4. 开发态 `..\..\..\apps\settings\build\windows\x64\runner\Release\dapeng_settings.exe`
5. `C:\Program Files\DapengIme\dapeng_settings.exe`

一个都找不到时弹一个说明框，把上面这些路径列出来——
因为设置页需要 Visual Studio 的「使用 C++ 的桌面开发」工作负载才能编译，见 `apps/settings/README.md`。

**为什么控制台里 `AddItem` 返回 E_FAIL**：语言栏项只在"有窗口、有焦点文档"的 TSF 宿主里
才挂得上去（记事本、浏览器、Office…）。`build\test_langbar.exe` 在控制台里跑，
能看到管理器正常、`AddItem` 失败，这是预期现象，不代表真实环境也失败。

**自查**：任意程序里切到大鹏输入法，然后看 `%TEMP%\dapeng_langbar.log`：

```
14:22:01 pid=8124 TF_CreateLangBarItemMgr    hr=0x00000000 OK
14:22:01 pid=8124 QI(thread_mgr)ItemMgr      hr=0x00000000 OK
14:22:01 pid=8124 AddItem(factory mgr)      hr=0x00000000 OK   ← 这一行是 OK 就说明挂上了
```

日志默认开（超过 64KB 自动重写）；`DAPENG_LANGBAR_LOG=0` 可关，
`DAPENG_LANGBAR_STYLE=0x10000` 可覆盖样式。缩略：`build\test_langbar.exe release\ime_tsf.dll`。

## 已知限制

1. **候选窗是自绘 popup**：未实现 `ITfCandidateListUIElement`，某些严格依赖 TSF 候选 UI 的应用可能显示异常。
2. **未处理外部文本修改**：没有 `ITfTextEditSink`，应用自己改文本时 composition 可能不同步。
3. **未实现 `OnLayoutChange`**：屏幕缩放/窗口移动时候选窗位置只在下次按键时更新。
4. **词典路径固定在 DLL 同目录**：暂时不支持注册表自定义路径或每用户词典目录。
5. **拼音按音节序列思考**：当前逐字母累积，模糊查询是字节级编辑距离；后续可按音节 id 改进。

## 调试

TSF DLL 无法单独运行，必须被应用进程加载。建议：

1. 先跑 `test_tsf.exe` 确认 COM 层正常。
2. 注册后在记事本里切换输入法，用 `OutputDebugStringA` 输出（可用 DebugView 查看）。
3. 修改代码后先 `ime_setup.exe /uninstall`，重建，再 `ime_setup.exe /install`；或者重启 `ctfmon.exe`。
4. 用 `ime_setup.exe /dryrun` 检查源目录、安装目录、权限判断，不改动系统。

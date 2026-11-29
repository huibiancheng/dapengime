# 跨平台中文输入法（纯本地 / 无云端）

一个共享核心、四端原生宿主的中文输入法项目。**不做云端、不做账号、不做遥测**：所有词典数据和用户词频都留在本机。

## 设计原则

1. **一份核心引擎，多个原生宿主**：核心是 C ABI 的静态库，Windows TSF / Linux Fcitx5 / Android IME / iOS 键盘扩展各自写薄壳调用。
2. **静态词典不可变**：`base.fst` 是最小化 DFA（DAWG），随程序发布，运行时 mmap 只读加载。
3. **用户词频本地可写**：用双数组 Trie（DAT）建本地词库，前缀可遍历、权重可原地改；快照 + WAL 落盘，不靠无限追加日志重放。
4. **完全离线**：没有任何网络模块。iOS 键盘扩展因此不需要申请"完全访问"权限。

## 词库来源（已下载到本地）

| 数据源 | 内容 | 规模 | 许可 |
|---|---|---|---|
| [ksqsf/THUOCL-pinyin](https://github.com/ksqsf/THUOCL-pinyin) | 清华开放中文词库 + 词级拼音 + DF 词频 | 11 个分类，15.5 万条 | 见仓库 |
| [mozillazg/phrase-pinyin-data](https://github.com/mozillazg/phrase-pinyin-data) | 词级拼音（含多音词正确读音，如 重庆=chongqing） | 41.3 万条 | MIT |
| [rime/rime-essay](https://github.com/rime/rime-essay) | 通用高频词 + 权重（繁体，构建时转简体） | 44.3 万条 | 见仓库 |
| [mozillazg/pinyin-data](https://github.com/mozillazg/pinyin-data) | 单字拼音兜底（8105 简体字表） | 8105 字 | MIT |

转换后合并去重：**282,768 条词条，226,947 个拼音键**。

- 词级拼音优先（准确），单字表仅作兜底（权重 ×0.8 降权）。
- 繁体词已过滤（Rime 里 30 万条繁体词跳过），只保留简体输入法候选。
- 权重统一用 `log10(freq+1) × 100` 压缩数量级。

GitHub 直连不通时，用 `https://fastly.jsdelivr.net/gh/<owner>/<repo>@master/<path>` 下载。

## 目录结构

```
ime/
├── core/
│   ├── include/ime_core.h      # C ABI 接口（跨平台唯一契约）
│   ├── include/ime_fst.h       # FST 构建器与只读 reader (v2)
│   └── src/
│       ├── ime_fst.cpp         # DAWG 最小化 + mmap 加载 + 三种查询
│       ├── ime_user_trie.cpp   # 用户词库：双数组 Trie + 快照/WAL
│       └── ime_core.cpp        # 候选表 + 用户词频合并 + 排序
├── tools/
│   ├── convert_lexicon.py      # 开源词库 -> 统一词典格式
│   ├── build_dict_v2.py        # 构建压缩 FST（Python，无需编译器）
│   ├── verify_format_v2.py     # 模拟 C++ reader 验证三种查询
│   ├── build_dict.cpp          # C++ 构建器（与 Python 格式一致）
│   ├── build_dict.py / verify_format.py   # 旧版 v1 工具（保留参考）
│   └── test_core.cpp           # 命令行测试
├── data/
│   ├── thuocl/*.csv            # THUOCL 原始词库（11 个分类）
│   ├── large_pinyin.txt        # 词级拼音表
│   ├── pinyin_full.txt         # 全量单字拼音表
│   ├── essay.txt               # Rime 通用词库
│   ├── lexicon.txt             # 转换后的统一格式词库
│   ├── base.fst                # 压缩 FST 结构（6.7 MB）
│   ├── keys.bin                # key -> 候选表偏移索引（5.5 MB）
│   └── candidates.bin          # 候选词表（6.1 MB）
└── platforms/windows/
    ├── tsf_ime.cpp             # TSF COM 外壳：输入处理 + composition + GDI 候选窗
    ├── tsf_ime.def             # DLL 导出表
    ├── test_tsf.cpp            # COM 冒烟测试（不注册系统输入法）
    ├── build_ts.bat            # MinGW 一键构建 + 生成安装脚本
    └── build/                  # 输出：ime_tsf.dll + 三个词典文件 + 安装脚本
```

## FST v2：为什么压缩率从 0% 提到 75.9%

v1 把候选表偏移当 value 存在终止节点上。因为每个拼音词的偏移都不同，终止态签名全不一样，DAWG 无法合并任何节点——117 万 trie 节点原样落盘（27 MB）。

v2 的关键改动：**FST 只存结构（`is_final` + 转移），value 移到独立的排序 key 数组**。

```
查询：拼音串 -> FST 走到终止态 -> DFS 重建完整 key -> 二分查 keys.bin 得候选表偏移
```

签名变成 `(is_final, 转移表)`，与具体 value 无关，结构相同的后缀可以合并：

| | 节点数 | 文件大小 |
|---|---|---|
| trie（未压缩） | 1,173,479 | — |
| v1（value 在节点） | 1,173,479 | base.fst 27 MB |
| **v2（结构 + 独立 value）** | **283,081（压缩 75.9%）** | **base.fst 6.7 MB** |

`zhong` / `wang` / `zhang` 的 `ang` 后缀在 v2 里确实复用了同一条 `g→终态` 路径。

## 二进制格式

### base.fst

```
[FstHeader]  24 bytes: magic 'IMEF' / version=2 / num_states / num_arcs / start_state / reserved
[FstState] x N, 12 bytes: arcs_begin(u32) / arcs_count(u32) / is_final(u32)
[FstArc]   x M,  8 bytes: label(u8) / pad(3) / target(u32)
```

### keys.bin

```
[u32 count] [u32 offsets[count]] [blob]
blob 项 = [u16 key_len][key bytes][u64 value=候选表偏移]
```

key 按字典序排列，`FstReader::lookup()` 用二分查找。

### candidates.bin

```
[u32 magic 'CAND'] [u32 count] [u32 offsets[count]] [候选块...]
候选块 = [u32 n] + n x { [u16 len][UTF-8 bytes][f32 weight] }
```

三份文件全是相对偏移、固定小端，可安全 mmap。

## 查询模式（C ABI）

| 模式 | 说明 |
|---|---|
| `IME_QUERY_PREFIX` | 前缀查询，输入法默认：输入 `zhong` 返回 `中/种/重/中文/中国...` |
| `IME_QUERY_EXACT` | 精确查询：只返回完整拼音对应的候选 |
| `IME_QUERY_FUZZY` | 模糊查询：编辑距离 ≤ max_edit 的所有候选（基于 Levenshtein 自动机） |

## 权重覆盖规则

- 默认权重来自词库词频（已 log 压缩）。
- 用户词频经 `ime_learn()` 累加，权重 = `100000 + log(1 + count)`，稳定置顶。
- 模糊命中按 `1 / (1 + edit_dist)` 衰减。

## 构建

### 方式一：纯 Python，从原始词库完整重建（当前可用）

```bash
python -m pip install zhconv          # 仅构建期需要：把 rime-essay 的繁体词转简体
python tools/convert_lexicon.py data data/lexicon.txt
python tools/build_dict_v2.py data/lexicon.txt data/base.fst data/candidates.bin data/keys.bin
python tools/verify_format_v2.py data/base.fst data/candidates.bin data/keys.bin
```

`zhconv` 只在构建词库时用到，运行时不依赖 Python。rime-essay 是繁体词频表，
不转换的话「因为/现在/已经/他们」这类高频虚词拿不到真实词频，会被同音生僻词
（淫威、易经）压到候选后面。

实测：75.8 万词条 / 47.8 万拼音键，构建约 40 秒，三种查询全通过。

### 方式二：C++ 核心引擎（MinGW 已验证）

本机已用 WinLibs MinGW-w64（GCC 16.2.0）编译通过。`build.bat` 也可在 PATH 有 `g++` 时直接使用。

```bash
# C++ 构建器与 Python 版生成的三个二进制文件 MD5 字节级一致
build/build_dict.exe data/lexicon.txt data/base.fst data/keys.bin data/candidates.bin
build/test_core.exe  data/base.fst data/keys.bin data/candidates.bin
```

### Windows TSF 外壳

```bash
cd platforms/windows
build_ts.bat
```

产物分两个目录：

**`platforms/windows/release/` — 一键发布包**：

- `ime_setup.exe` — 安装/卸载程序，双击显示菜单，自动弹 UAC 提权
- `ime_tsf.dll` — TSF 输入法 COM 组件（全静态链接，除系统 DLL 外无额外依赖）
- `base.fst` / `keys.bin` / `candidates.bin` — 词典，必须与 DLL 放同一目录
- `install.bat` / `uninstall.bat` — 命令行快捷方式

把整个 `release/` 目录交给用户，双击 `ime_setup.exe` 安装，出现「设置 → 应用」里的卸载项；再次运行选「卸载」即可干净移除（注销 TSF 各类别、删文件、删注册表、清 HKCU 缓存）。`/dryrun` 参数只打印不改动。

**`platforms/windows/build/` — 开发验证**：`test_tsf.exe`（COM 冒烟测试）、`test_setup.exe`（安装器逻辑回归测试）。

双击 `ime_setup.exe` 弹出图形安装向导。安装后注销并重新登录，在 Windows 语言设置里添加“大鹏输入法 / dapeng”。用户词频写在 `%LOCALAPPDATA%\DapengIme\` 下（`user.txt` 是 WAL，`user.dat` 是快照），完全本地。

TSF 外壳已实现：

- `ITfTextInputProcessor` / `ITfKeyEventSink` / `ITfCompositionSink`
- 拼音 composition 预编辑串 + GDI 候选窗（数字/空格/回车选词，方向键切换，Esc 取消）
- `DllGetClassObject` / `DllCanUnloadNow` / `DllRegisterServer` / `DllUnregisterServer`
- TSF 类别与语言 profile 注册（键盘 TIP + 沉浸式/托盘/UIElement 能力）

## 当前完成状态

| 组件 | 状态 |
|---|---|
| 开源词库下载 + 转换（28 万词条） | ✅ 完成 |
| FST v2 / DAWG 压缩（75.9%） | ✅ 已实现并通过 Python 验证 |
| 精确 / 前缀 / 模糊查询 | ✅ 全部验证通过 |
| 磁盘二进制格式 + mmap | ✅ 格式验证通过 |
| 用户词频覆盖 + 排序 | ✅ 已实现 |
| C++ 核心引擎编译 | ✅ MinGW 编译通过，与 Python 构建器字节级一致 |
| Windows TSF 外壳 | ✅ 已实现，COM 冒烟测试通过 |
| Windows 一键安装/卸载 exe | ✅ 已实现，UAC 提权 + 卸载项 + 干净卸载，回归测试通过（系统注册需用户实测） |

## 后续平台接入

| 平台 | 入口 | 接核心的方式 |
|---|---|---|
| Windows | TSF in-proc COM DLL | C ABI 直接链接 |
| Linux | Fcitx5 addon | C ABI 静态链接 |
| Android | InputMethodService | JNI 加载 .so |
| iOS | 键盘扩展 + App Group | C ABI / `@_silgen_name` |

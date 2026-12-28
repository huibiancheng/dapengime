# 大鹏输入法 Benchmark（对外规格页）

> 版本：v0.2.1 ｜ 实测日期：2026-12-29 ｜ 平台：Linux x86_64（同一台机器复测）
>
> 本页是给**技术选型 / 采购 / 集成商**看的可复现规格：延迟、启动、内存、体积、质量五类指标，
> 每条都附复现命令。**质量数字的权威来源是 [`docs/EVAL_BASELINE.md`](docs/EVAL_BASELINE.md)**
> （由 `tools/eval_ime.py` 自动生成，勿手改）；本页的延迟/启动/体积为手测，每次发版前复测。
>
> 引用格式：大鹏输入法 v0.2.1 Benchmark，2026-12-29。

## 0. 一句话规格

- 纯本地 C++ 输入法引擎（C ABI），**核心无网络代码**，无需账号、无遥测、无 GPU 依赖；
- Windows TSF / Linux IBus / Android IME 三端可用，macOS / iOS 有源码待真机验证；
- 词库 95 万词条 / 64.4 万拼音键，运行时数据 **≈ 54 MB**（含 8M 端侧重排模型）；
- 逐键输入 **p50 ≈ 3.1 ms**，冷启动到可打字 **≈ 33 ms**（热态），常驻内存峰值 **≈ 91 MB**；
- 整句输入（997 句留出集）全拼 top-1 **67.3%**、词级 top-1 **94.2%** / top-9 **100%**。

## 1. 测试环境与方法

| 项 | 值 |
|---|---|
| CPU / 线程 | Intel Core Ultra 7 270K Plus（24 线程） |
| 内存 / 系统 | 46 GiB / Debian，kernel 7.3.11+deb14-amd64 |
| 编译器 | g++ 16.2.0，`-std=c++17 -O2` |
| 配置 | 默认全开：全量词库 + 端侧神经重排 + 备选切分 + 简拼/混拼/整句/模糊 |
| 数据目录 | 仓库 `data/`（`base.fst` / `keys.bin` / `candidates.bin` / `data/reranker/`） |
| 负载 | 复测时系统 load average ≈ 2.2（共享开发机，未绑核、未做 CPU 隔离） |

> 延迟类数字与 CPU 型号、频率、系统负载强相关。**下表为同机横向对比口径，不构成 SLA 承诺**；
> 正式验收请在空闲目标机上按第 7 节复跑（建议 `taskset -c 0` 绑核）。

## 2. 逐键输入延迟（`tools/bench_session.cpp`）

口径：`ImeSession` 模拟真实逐键输入，每 `insert` 一个字母立即 `query`，39 段回归语料 ×
5 轮 = 2615 次按键，取全部按键延迟分布（含取候选、排序、端侧重排）。

| 指标 | 本次复测（默认） | 关闭端侧重排 `DAPENGIME_RERANK=0` | README 历史记录（旧构建） |
|---|---:|---:|---:|
| p50 | **3129.6 µs** | 2515.3 µs | 915.8 µs |
| p90 | **12876.5 µs** | 11618.8 µs | 5386.9 µs |
| p95 | **18238.4 µs** | 16002.4 µs | 6620.0 µs |
| p99 | **35328.4 µs** | 33430.2 µs | 8099.2 µs |
| max | **50368.7 µs**（`womenyiqiquchifa`） | 46515.7 µs | 8991.6 µs |

说明：

- 四次连续复测 p50 在 3129.6 – 3151.7 µs 之间，**波动 < 1%**，同机稳定。
- 端侧 8M 神经重排（ONNX，CPU 无 GPU）在 p50 上约 **0.6 ms**；关闭后 p50 降约 20%，
  p99 仅降约 5%——p99 的长尾来自长串整句解码（备选切分 / 模糊纠错路径），主要不是重排。
- 与 README 历史记录（2026-12 早期构建）的差异**尚未逐项归因**（新增备选切分、词库增长、
  共享机负载均可能贡献），**跨版本对比请固定同一台机器、同一 `data/` 快照复测**。
- 日常短句（≤ 4 个音节）延迟显著低于长串；上表 max 对应 20+ 字母连续输入。

## 3. 启动与切换开销（`tools/bench_startup.cpp`）

语义拆分：`ime_open` = 词库 mmap 建图 + 用户词库加载 + 搭配种子 + 重排模型初始化；
`首查` = 第一次触碰 mmap 页；`整句组句` = 一次 20+ 字母整句解码。

| 指标 | 首轮（真冷） | 热态中位（轮 2–5） |
|---|---:|---:|
| `ime_open` | 79.7 – 91.4 ms | **32.6 – 34.4 ms** |
| 首次查询 | 0.15 ms | 0.14 ms |
| 整句组句 | — | 4.70 ms |
| `ime_close` | — | 2.38 ms |
| 一次切应用（open + close） | — | **35.0 – 36.7 ms** |

- 关闭端侧重排时 `ime_open` 热态为 **16.3 – 18.1 ms**：重排模型（ORT session）初始化约占 **16 ms**，
  其余为词库映射与用户词库；模型加载只在 `ime_open` 发生一次，不在按键路径上。
- `ime_open` 热态 33 ms 里大部分是 mmap 建图与页表建立，**不产生常驻堆分配**（见下节 RSS）。

## 4. 体积与内存

运行时数据（`data/` 与 `models/reranker-8m/`，2026-12-29 实测）：

| 文件 | 大小 | 作用 |
|---|---:|---|
| `base.fst` | 7.01 MB | 最小化 DFA 词典 + 前缀热点索引 IPFX |
| `candidates.bin` | 13.19 MB | 候选表（词 → 权重/拼音） |
| `keys.bin` | 9.50 MB | 拼音键表 |
| `abbrev.bin` | 4.47 MB | 简拼索引（18.1 万键） |
| `word_bigram.bin` | 4.58 MB | 词级二元搭配（60 万条） |
| `bigram_seed.bin` | 2.66 MB | 字级搭配种子 |
| `word_trigram.bin` | 2.29 MB | 词级三元搭配（40 万条） |
| `word_unigram.bin` | 2.27 MB | 词频（28.6 万词） |
| `emoji.bin` | 0.47 MB | 表情索引 |
| `initial.bin` | 0.01 MB | 首字母单字表 |
| `lm_step.ort` + `vocab.json` | 7.92 MB | 8M 端侧神经重排模型（ONNX，可关） |
| **合计** | **≈ 54.4 MB** | 另 `eng.bin`（0.4 MB，英文词库）按需下载，不计入 |

- 全部数据文件 **mmap 只读加载**，按需换页；`data/` 可由安装包内置或外置。
- `bench_startup` 峰值常驻内存（`Maximum resident set size`）**≈ 91 MB**（含 mmap 页与 ORT 模型；
  关闭重排未单独测）。无 GPU、无网络缓冲、无常驻后台线程池要求。
- 安装包体积（Windows zip / deb / APK）见 Releases 附件；Android 侧另有 ORT 裁剪版本。

## 5. 输入质量（`docs/EVAL_BASELINE.md`，自动生成）

评测集：**997 句** LCCC valid 留出集（未参与词典/ngram 统计，3–10 字），每句 4 种输入
（全拼 / 简拼 / 混拼 / 全拼 1 处邻键错）；**500 个** 2–4 字高频词做精确查询。
引擎为真实 `ime_query_unified`（全量词库 + bigram/trigram + 8M 重排），不挂用户词库。

**句子级（带上一句上下文，top-k = gold 出现在最终候选前 k 位）**

| 模式 | 用例 | top-1 | top-5 | top-16 | MRR | 平均选词键 | 含拼音总按键 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 全拼 | 997 | **67.30%** | 78.54% | 79.24% | 0.723 | 4.53 | 21.74 |
| 简拼 | 997 | 6.02% | 8.73% | 9.83% | 0.071 | 15.56 | 21.68 |
| 混拼 | 997 | 9.23% | 12.64% | 13.94% | 0.107 | 14.91 | 26.15 |
| 全拼 + 1 处邻键错 | 997 | 7.22% | 10.43% | 12.14% | 0.084 | 15.30 | 32.51 |

- 全拼无上下文 top-1 为 65.70%；上下文消融 **+1.60pp**（全拼），其余模式 ≤ +0.10pp。
- 简拼 / 混拼 / typo 的数字来自**只有声母的 6–10 字随机长句**，歧义极大（同一声母串往往
  对应多条合法句子），属严苛下限；短句、常用语、固定搭配场景另有回归语料覆盖，不在这张表内。
- 全拼 top-1 错误的归因（带上下文，326 条）：**A 召回 188 / B 判别 81 / C 短路抢占 53 / D 词表 4**；
  「召回」是下一阶段主要瓶颈（见 `docs/EVAL_BASELINE.md` 第 4 节）。

**词级（精确查询 `EXACT`，top-9）**

| 集合 | 用例 | top-1 | top-9 | MRR@9 |
|---|---:|---:|---:|---:|
| 全部 2–4 字词 | 500 | **94.20%** | **100.00%** | 0.969 |

**关键功能行为（见 `README.md`）**：多音字全读音（571 字）、词级读音（重庆=chongqing）、
v 代 ü、简拼/混拼、模糊容错（默认生效）、整句组句（Viterbi + n-gram + 神经重排）、
表情输入、全角标点。回归测试 412 条 + Android Java 用例 1311 项全过。

## 6. 平台、离线与适用场景

| 平台 | 状态 | 形态 |
|---|---|---|
| Windows 10/11 x64 | 可用 | TSF in-proc COM + 一键安装/卸载 exe |
| Linux | 可用 | IBus 引擎 + Flutter 设置页，amd64 deb |
| Android 8.0+ | 可用 | InputMethodService + 九宫格 / 声韵双拼，arm64-v8a APK |
| macOS 11+ / iOS | 源码与构建脚本已提供 | 待真机编译验证 |

- **纯本地**：C++ 核心无任何网络代码；桌面端零联网；Android 仅英文词库按需下载（可选，可关）。
- **无账号、无遥测、无广告 SDK**；iOS 键盘扩展因此不需要“完全访问”。
- 适合：内网 / 离线 / 信创（x86 与 ARM 均为纯 C++ 核心）、车机与工业 HMI（无 GPU、低内存）、
  对输入内容不出本机有合规要求的场景。**不提供**方言模糊音、五笔、手写。

## 7. 复现命令

```bash
# 0) 词库数据（clone 后一次；已有 data/ 可跳过）
python tools/fetch_dict.py

# 1) 编译两个 bench（需要 onnxruntime 头文件与库；路径按本机发行版/打包位置调整）
ORT_INC=platforms/android/app/src/main/cpp/onnxruntime/include
ORT_LIB=/usr/lib/x86_64-linux-gnu/libonnxruntime.so.1.32
g++ -std=c++17 -O2 -Icore/include -I"$ORT_INC" tools/bench_session.cpp core/src/*.cpp \
    -o build/bench_session "$ORT_LIB" -lpthread
g++ -std=c++17 -O2 -Icore/include -I"$ORT_INC" tools/bench_startup.cpp core/src/*.cpp \
    -o build/bench_startup "$ORT_LIB" -lpthread

# 2) 延迟与启动（建议绑核：taskset -c 0 ./build/bench_session data 5）
./build/bench_session data 5      # 逐键延迟分布，默认含端侧神经重排
DAPENGIME_RERANK=0 ./build/bench_session data 5   # 对照：关闭重排
/usr/bin/time -v ./build/bench_startup data 5     # 启动 + 内存峰值（RSS 看最后几行）

# 3) 质量基线（会重写 docs/EVAL_BASELINE.md，勿手改其中的数字）
.venv-corpus/bin/python tools/gen_eval_set.py     # 仅重抽样时需要；固定种子结果一致
python3 tools/eval_ime.py
```

## 8. 口径与局限（请连同结论一起引用）

1. **延迟**为单线程、单进程、共享开发机、未绑核口径；不同 CPU/负载下数值可差数倍，
   只用于同机 A/B 对比；SLA 需在目标硬件上单独测量并写入合同。
2. **端到端输入延迟**（Windows TSF 候选窗渲染、Android 真机按键→上屏）**未包含**，需真机仪测。
3. **质量**评测集是通用新闻/口语留出集，不是任何行业语料；行业词库（医疗/法律/金融等）
   会显著改变 top-1，采购前应用自有语料复跑。
4. 简拼 / typo 的 top-1 是**严格下限**（见第 5 节说明），不可直接与全拼数字并列做选型比较。
5. `data/` 随版本更新，跨版本对比必须固定数据快照与机器；本页数字对应 v0.2.1 的 `data/`。
6. 未测：Android / iOS 真机内存与启动、并发多实例、低端 ARM（飞腾/鲲鹏）实测——这些是
   下一版要补齐的对外规格项。

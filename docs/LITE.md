# 大鹏输入法 lite 版规格与对比（对外页）

> 版本：v0.2.1 ｜ 实测日期：2026-12-29 ｜ 平台：Linux x86_64（与主 Benchmark 同机同口径）
>
> 本页回答一个问题：**同一套核心，不打神经重排和 ngram 表，能省多少？**
> 全部数字为实测（`tools/bench_lite_vs_full.cpp`、`tools/bench_session.cpp`、`tools/bench_startup.cpp`），
> 复现命令见第 5 节。引用格式：大鹏输入法 lite 版规格，2026-12-29。

## 0. 一句话结论

- **安装包 45.7 MB → 15.2 MB（-67%）**；引擎二进制不再依赖 onnxruntime，
  动态库从 43 个降到 7 个（ibus/glib/std 基础库）；
- **常驻内存峰值 84.3 MB → 27.0 MB（-68%）**；
- **逐键延迟 p50 1.30 ms → 0.67 ms（-48%）、p99 6.27 ms → 4.30 ms（-31%）**；
- 功能不缩水：全拼 / 简拼 / 混拼 / 整句组句 / 用户词频学习 / 模糊容错 / 全角标点全部保留，
  只牺牲**整句歧义消解的排序质量**（无 n-gram 统计与神经重排参与候选排序）。

## 1. 什么是 lite 版

`-DDAPENGIME_LITE=1` 编译同一份核心源码（见 `core/include/ime_build.h`），关掉两件事：

| 关掉 | 常规版里的作用 | lite 版的替代 |
|---|---|---|
| 端侧神经重排（ONNX 8M 模型） | 整句候选按左上下文 LM 打分重排 | 直接按 n-best 顺序上屏 |
| n-gram 表（word_bigram / word_trigram / word_unigram / bigram_seed） | 整句 DP 与重排的搭配/词频信号 | 词典 unigram 权重 + 用户 bigram |

词库侧 lite 安装包只带 **基础词库**（`base.fst` + `keys.bin` + `candidates.bin` +
`initial.bin`），默认保留简拼索引 `abbrev.bin` 与表情索引 `emoji.bin`（可用
`DAPENGIME_LITE_ABBREV=0` / `DAPENGIME_LITE_EMOJI=0` 再裁掉）。

**为什么能安全降级**：引擎所有可选数据（ngram 表、重排模型、简拼、表情）本来就按
「文件缺失 → 静默关闭」设计，lite 只是把"不打进包"和"不加载"固化成编译开关，
常规版行为零变化（回归测试全量通过，见第 4 节）。

## 2. 实测对比（同机、`taskset -c 2` 绑核、g++ 16.2 -O2）

### 2.1 体积与依赖

| 项 | 常规版 | lite 版 |
|---|---:|---:|
| deb 安装包 | **45.7 MB** | **15.2 MB** |
| 引擎二进制 DT_NEEDED | ibus/glib/std + onnxruntime 及 42 个依赖子库 | 仅 ibus/glib/std 基础库（7 个） |
| 运行时数据文件 | 9 个（含 3 张 ngram 表 + 重排模型） | 4–6 个（基础词库，简拼/表情可选） |
| 数据目录体积 | ≈ 54.9 MB | ≈ 27.0 MB（含简拼+表情）/ ≈ 22.5 MB（不含） |

### 2.2 逐键输入延迟（`bench_session`，39 段 × 3 轮，绑核）

| 指标 | 常规版 | lite 版 | 变化 |
|---|---:|---:|---:|
| p50 | 1297.8 µs | **666.6 µs** | -48% |
| p90 | 3959.5 µs | **2838.0 µs** | -28% |
| p95 | 4781.6 µs | **3491.8 µs** | -27% |
| p99 | 6267.2 µs | **4298.9 µs** | -31% |
| max | 8139.8 µs（`womenyiqiquchifanba`） | 5149.1 µs（`womenmingtianxiawusand`） | -37% |

### 2.3 启动与常驻内存（`bench_startup` / `bench_lite_vs_full`，绑核）

| 指标 | 常规版 | lite 版 | 变化 |
|---|---:|---:|---:|
| `ime_open` 热态中位 | 22.9 ms | **9.7 ms** | -58% |
| 一次切应用（open + close） | 24.3 ms | **10.2 ms** | -58% |
| 整句组句（热态中位） | 1.52 ms | 1.21 ms | -20% |
| 常驻内存峰值 VmHWM | 84.3 MB | **27.0 MB** | -68% |

> 口径说明：内存为独立进程、`bench_lite_vs_full` 读 `/proc/self/status` 的 VmHWM；
> 常规版含 ORT 模型会话与 ngram 表 mmap 页。若 lite 版只装基础词库（不带简拼/表情），
> 实测 VmHWM 进一步降到 **20.3 MB**（同机同口径）。

## 3. 质量代价（诚实口径）

lite 版**没有** n-gram 统计与神经重排参与排序，整句歧义消解弱于常规版。
具体差异（同一评测集）：

- 全拼整句 top-1 会从 67.70% 下降（降幅未单独跑评测集，量级参考：关闭重排时
  主 Benchmark 第 2 节的消融，p50 降 34%、质量数字见 `docs/EVAL_BASELINE.md` 的
  `DAPENGIME_RERANK=0` 对照）；
- 同音歧义句（"我要西安" vs "我要先看"、"明天见" vs "明天吉安"）首位可能不是最优解，
  但候选都在，用户多按一次选词键即可；
- 词级精确查询（94.2% top-1）不受影响——它走词典权重，不依赖 ngram。

**适用场景**：车机 / 工业 HMI / 嵌入式终端 / 低配信创设备 / 对内存与包体积极度敏感
的集成场景，以及"能打字就行、排序质量可接受"的轻量部署。
**不适用场景**：对整句候选首位准确率有硬要求的场景（请装常规版）。

## 4. 验证状态

- `DAPENGIME_LITE=1 bash test/run_tests.sh` 全过（test_regress / test_alt_split 两条
  排序质量断言按设计跳过，其余 400+ 条功能断言全过）；
- 常规版 `bash test/run_tests.sh` 全过（含重排与 ngram 的全部回归，0 失败）；
- 两种构建的 deb 均实测打包成功：`dapeng-ime_0.2.1_amd64.deb`（45.7 MB）与
  `dapeng-ime-lite_0.2.1_amd64.deb`（15.2 MB），lite 包 `Conflicts: dapeng-ime`。

## 5. 复现命令

```bash
# 0) 词库数据（已有 data/ 可跳过）
python tools/fetch_dict.py

# 1) 编译两个变体的 bench（lite 不需要 onnxruntime）
ORT_INC=platforms/android/app/src/main/cpp/onnxruntime/include
ORT_LIB=/usr/lib/x86_64-linux-gnu/libonnxruntime.so.1.32
# 常规版
g++ -std=c++17 -O2 -Icore/include -I"$ORT_INC" tools/bench_lite_vs_full.cpp core/src/*.cpp \
    -o build/bench_lv_full "$ORT_LIB" -lpthread
# lite 版
g++ -std=c++17 -O2 -DDAPENGIME_LITE=1 -Icore/include tools/bench_lite_vs_full.cpp core/src/*.cpp \
    -o build/bench_lv_lite -lpthread

# 2) 延迟 / 启动 / 内存（绑核，各自独立进程）
taskset -c 2 ./build/bench_lv_full data 5   # 常规：延迟中位 + VmHWM
taskset -c 2 ./build/bench_lv_lite data 5   # lite：延迟中位 + VmHWM

# 3) 逐键延迟分布
g++ -std=c++17 -O2 -DDAPENGIME_LITE=1 -Icore/include -I"$ORT_INC" tools/bench_session.cpp \
    core/src/*.cpp -o build/bench_sess_lite -lpthread
taskset -c 2 ./build/bench_sess_lite data 3

# 4) 打 lite 安装包（可选裁剪简拼/表情）
bash packaging/linux/deb/build-deb.sh --lite
DAPENGIME_LITE_ABBREV=0 DAPENGIME_LITE_EMOJI=0 bash packaging/linux/deb/build-deb.sh --lite
```

## 6. 口径与局限

1. 数字对应 v0.2.1 与当前 `data/` 快照；跨版本对比必须固定数据与机器。
2. 延迟为单线程单进程、共享开发机绑核口径，只用于同机 A/B；SLA 需在目标硬件实测。
3. lite 版质量数字未跑完整评测集（`tools/eval_ime.py` 目前按常规配置评测），
   如需对外承诺 lite 的 top-1，需补跑 lite 配置评测。
4. Android / iOS 真机内存与启动未测；CMake 已提供 `-DDAPENGIME_LITE=ON` 开关。

# 大鹏输入法开发者指南

本文面向想参与开发、构建或二次分发的开发者。普通用户请看 [README.md](README.md) 和 [USER_GUIDE.md](USER_GUIDE.md)。

---

## 1. 环境准备

### 1.1 必需工具

| 工具 | 用途 | 版本要求 |
|---|---|---|
| Python 3.10+ | 词库构建、语料处理、测试脚本 | 3.10 或更高 |
| g++ (GCC 12+) | C++ 核心引擎、ngram 构建器 | C++20 |
| JDK 17 | Android 侧 Java 测试 | 17 |
| Node.js 18+ | Flutter 设置页构建 | 18 或更高 |
| Flutter SDK | 设置页 UI | 3.x |

### 1.2 可选工具

| 工具 | 用途 |
|---|---|
| MinGW-w64 | Windows 本地编译 TSF 外壳 |
| Android SDK + NDK | 编译 Android APK |
| IBus 开发库 | Linux IBus 引擎构建 |
| onnxruntime | 常规版（非 lite）的整句重排模型 |

---

## 2. 获取词库数据

词库数据不在 git 仓库里，以 GitHub Release 附件分发。clone 仓库后先下载：

```bash
# 三选一
python tools/fetch_dict.py          # Python 版
tools/fetch_dict.sh                 # Linux/macOS，免 Python
tools\fetch_dict.bat                # Windows，免 Python
```

下载后 `data/` 目录应包含：

| 文件 | 说明 |
|---|---|
| `base.fst` | 双数组 Trie 主词典 |
| `keys.bin` | 拼音键索引 |
| `candidates.bin` | 候选表 |
| `abbrev.bin` | 简拼/混拼索引（v3） |
| `initial.bin` | 首字母单字表 |
| `polyphone.txt` | 多音字表 |
| `word_bigram.bin` | 词级 bigram |
| `word_trigram.bin` | 词级 trigram |
| `word_unigram.bin` | 词级 unigram |
| `eng.bin` | 英文词库（可选） |
| `emoji.bin` | 表情索引（可选） |

验证数据完整性：

```bash
python tools/verify_manifest.py
```

---

## 3. 从原始词库完整重建

如果你要修改词库内容或重新生成数据文件：

```bash
# 安装构建期依赖
python -m pip install zhconv

# 1. 多音字表
python tools/build_polyphone.py data

# 2. 词库转换（rime-essay 繁体 → 简体）
python tools/convert_lexicon.py data data/lexicon.txt

# 3. 主词典（base.fst / keys.bin / candidates.bin）
python tools/build_dict_v2.py data/lexicon.txt data/base.fst data/candidates.bin data/keys.bin

# 4. 简拼索引（v3）
python tools/build_abbrev.py data/lexicon.txt data/abbrev.bin
python tools/extend_abbrev.py data/abbrev.bin data/lexicon.txt data/abbrev.bin

# 5. 首字母表
python tools/build_initial.py data/lexicon.txt data/initial.bin

# 6. 表情索引（需 python3-emoji）
python tools/build_emoji.py

# 7. 验证
python tools/verify_format_v2.py data/base.fst data/candidates.bin data/keys.bin
```

---

## 4. 语料库与 n-gram 构建

### 4.1 语料来源

当前使用 20 个可商用许可语料文件，合计 **19.404 亿汉字**。逐文件用量、许可和复现命令见 `~/dev/corpus/CORPUS_INDEX.md`（本地文件，不在仓库里）。

主要来源：

| 语料 | 规模 | 许可 |
|---|---|---|
| LCCC（口语对话） | 5.575 亿字 | MIT / Apache-2.0 |
| 贴吧（孙笑川吧/弱智吧） | 1.235 亿字 | ODC-BY |
| 维基百科 | 1.500 亿字 | CC BY-SA 4.0 / GFDL |
| 知乎问答 | 1.637 亿字 | ODC-BY |
| FineWeb-2 | 2.338 亿字 | ODC-BY |
| IndustryCorpus2 行业子库 | 2.539 亿字 | Apache-2.0 |
| 其他（新闻/小说/医疗/游戏等） | 4.578 亿字 | 各异 |

### 4.2 语料预处理

口语语料（LCCC + AISHELL）：

```bash
python3 tools/prep_corpus_text.py --lccc lccc_base_train.jsonl.gz lccc_large.jsonl.gz \
    --aishell1 aishell1_transcript.txt --out corpus_spoken.txt
```

贴吧语料：

```bash
.venv-corpus/bin/python tools/prep_tieba_corpus.py --raw tieba/ --out corpus_tieba.txt
```

网页/新闻/维基/知乎等：

```bash
python3 tools/fetch_corpus.py --preset novel --max-chars 80000000 --out corpus_novel.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset baai_news --max-chars 80000000 --out corpus_news_cn.txt
# 更多 preset 见 tools/fetch_hf_corpus.py --help
```

### 4.3 n-gram 构建

编译 C++ 加速构建器：

```bash
mkdir -p build && g++ -O3 -std=c++20 -o build/ngram_builder tools/ngram_builder.cpp
```

运行构建（19.404 亿字全量约 17 分钟）：

```bash
./build/ngram_builder --corpus corpus_spoken.txt corpus_tieba.txt corpus_novel.txt \
    corpus_wiki.txt corpus_zhihu2026.txt corpus_zhihu2026_2.txt corpus_fineweb2.txt \
    corpus_edu_cci2.txt corpus_medical.txt corpus_taptap.txt corpus_news_cn.txt \
    corpus_webtext2_hq.txt corpus_c4.txt corpus_histories.txt \
    corpus_industry2_game.txt corpus_industry2_film.txt corpus_industry2_lit.txt \
    corpus_industry2_sports.txt corpus_industry2_hotel.txt corpus_industry2_tourism.txt \
    --lexicon data/lexicon.txt \
    --max-chars 0 --vocab-top 150000 --min-count 12 --max-pairs 600000 \
    --out data/word_bigram.bin --tri-out data/word_trigram.bin \
    --uni-out data/word_unigram.bin --uni-min-count 2 \
    --tri-top 100000 --tri-min-count 4 --max-triples 300000
```

参数说明：

| 参数 | 说明 |
|---|---|
| `--max-pairs` | bigram 保留条数上限（默认 60 万） |
| `--max-triples` | trigram 保留条数上限（默认 30 万） |
| `--vocab-top` | 词表截断（默认 15 万） |
| `--min-count` | 词对最小共现次数（默认 12） |
| `--uni-min-count` | unigram 最小出现次数（默认 2） |

评估 n-gram 质量：

```bash
python3 tools/eval_ngram.py --corpus lccc_valid.txt \
    --bigram data/word_bigram.bin --trigram data/word_trigram.bin
```

---

## 5. 构建各端

### 5.1 C++ 核心引擎

```bash
# 开发测试
test/run_tests.sh          # Linux/macOS
test/run_tests.bat         # Windows

# 只跑 Android 侧 Java 测试
test/run_android_tests.sh
```

### 5.2 Linux IBus 引擎

```bash
cd platforms/linux/ibus
./build.sh                 # 常规版（需 onnxruntime）
DAPENGIME_LITE=1 ./build.sh  # lite 版（无需 onnxruntime）
```

### 5.3 Windows TSF 外壳

```bash
cd platforms/windows
build_ts.bat
```

### 5.4 Android APK

```bash
cd platforms/android
./gradlew assembleDebug
```

### 5.5 Flutter 设置页

```bash
cd apps/settings
flutter pub get
flutter build apk          # Android
flutter build windows      # Windows
flutter build macos        # macOS
```

---

## 6. 打包发布

### 6.1 Linux deb 包

```bash
cd packaging/linux/deb
./build-deb.sh              # 常规版
./build-deb.sh --lite       # lite 版
```

### 6.2 Windows 发布包

```bash
cd platforms/windows
build_ts.bat
pack_release.bat            # 产出 dist\dapeng-ime-windows-<VERSION>.zip
```

### 6.3 Linux/macOS 通用包

```bash
cd packaging/windows
./make-release-archive.sh   # 产出 zip + tar.xz
```

---

## 7. 测试

### 7.1 测试套件

| 命令 | 内容 |
|---|---|
| `test/run_tests.sh` | 全部测试（C++ 回归 + Android Java + 数据校验） |
| `test/run_android_tests.sh` | 只跑 Android 侧 Java 用例 |
| `test/run_tests.bat` | Windows 全套 |

### 7.2 关键测试

| 测试 | 说明 |
|---|---|
| `test_regress` | 437 条回归断言（单引号切分、拼错纠正、候选层次、学词校验等） |
| `SyllableLayoutTest` | 声韵双拼键位表（23 声母 + 10 零声母韵母 + 404 音节） |
| `BackspacePlannerTest` | 退格行为决策 |
| `verify_manifest.py` | 数据文件完整性 |
| `check_builders.py` | Python/C++ 双构建器输出比对 |

### 7.3 数据校验

```bash
python tools/verify_manifest.py                    # data/ 与 manifest.json 核对
python tools/verify_format_v2.py data/base.fst data/candidates.bin data/keys.bin
python tools/verify_syllable_layout.py             # 声韵双拼键位表核对
```

---

## 8. 目录结构

```
dapengime/
├── core/                    # C++ 核心引擎（平台无关）
│   ├── include/
│   │   ├── ime_core.h       # 公开 C ABI
│   │   └── ime_build.h      # 构建配置（lite 宏）
│   └── src/
│       ├── ime_core.cpp     # 引擎实现
│       ├── ime_rerank.cpp   # 整句重排（ONNX）
│       └── ...
├── platforms/               # 各端外壳
│   ├── windows/             # TSF 外壳
│   ├── linux/ibus/          # IBus 引擎
│   ├── android/             # Android IME
│   ├── macos/               # macOS 输入法
│   └── ios/                 # iOS 键盘
├── apps/settings/           # Flutter 设置页
├── tools/                   # 构建/验证/语料工具
├── test/                    # 测试套件
├── data/                    # 词库数据（gitignore，需下载）
├── docs/                    # 文档
└── packaging/               # 打包脚本
```

---

## 9. 常见问题

### Q: 词库数据下载失败？

A: 检查网络，或手动从 [Releases](https://github.com/huibiancheng/dapengime/releases) 下载 `dicts-v0.1.25` 附件解压到 `data/`。

### Q: 构建时提示缺 onnxruntime？

A: 用 lite 模式构建（`DAPENGIME_LITE=1`），或安装 onnxruntime 开发包。

### Q: Android 测试跑不了？

A: 需要 JDK 17。设置 `JAVA_HOME` 或确保 `javac` 在 PATH 里。

### Q: 如何添加新的专业词库？

A: 在 `data/dicts.json` 里添加条目，然后运行 `python tools/build_pro_dicts.py`。词库格式见 `tools/build_pro_dicts.py` 头部注释。

### Q: n-gram 构建太慢？

A: 用子集语料测试（`--max-chars 100000000`），或调小 `--max-pairs` / `--max-triples`。

---

## 10. 相关文档

- [README.md](README.md) — 项目总览、功能、性能
- [USER_GUIDE.md](USER_GUIDE.md) — 用户使用手册
- [docs/LITE.md](docs/LITE.md) — lite 版规格
- [docs/PERFORMANCE.md](docs/PERFORMANCE.md) — 性能基准
- [docs/RELEASING.md](docs/RELEASING.md) — 发布流程
- [AGENTS.md](AGENTS.md) — AI 协作约定

---

*最后更新：2026-12-29*

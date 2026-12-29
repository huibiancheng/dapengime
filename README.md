# 大鹏输入法，跨平台中文输入法（纯本地 / 无云端）

一个共享核心、四端原生宿主的中文输入法项目。**不做云端、不做账号、不做遥测**：所有词典数据和用户词频都留在本机。

> 普通用户请阅读 [用户手册](USER_GUIDE.md)；本文档面向开发者和贡献者；性能与质量规格见 [BENCHMARK.md](BENCHMARK.md)，精简版（lite）规格见 [docs/LITE.md](docs/LITE.md)。

---

## 🏢 企业 / 商业合作

**如果你的产品需要中文输入，但不想/不能接入云端输入法，我们可以聊。**

### 为什么选大鹏输入法

| 需求 | 大鹏的方案 |
|---|---|
| **数据不出内网** | 100% 离线，无网络请求，无遥测，无账号 |
| **合规审计** | GPL3 + 商业双协议，源码可审计，无闭源黑盒 |
| **低资源设备** | lite 版：27MB 内存、15MB 安装包、7 个动态库依赖（无 onnxruntime） |
| **快速集成** | C ABI 核心，Windows TSF / Linux IBus / Android IME / iOS 键盘扩展五端验证 |
| **行业定制** | 支持私有词库热加载（医疗/法律/金融/汽车等行业术语） |

### 适用场景

- **车机 / 工控 HMI**：嵌入式 Linux / QNX，低内存，无网络
- **政企 / 涉密终端**：等保 / 密评要求数据本地化
- **信创替代**：麒麟 / 统信 UOS，龙芯 / 飞腾 / 鲲鹏平台
- **教育平板 / 儿童手表**：家长管控，无广告，无遥测
- **海外中文版**：避免中国云服务的合规风险

### 合作方式

| 方式 | 说明 |
|---|---|
| **SDK 授权** | 核心引擎 + 词库，按设备量或项目制授权 |
| **行业词库定制** | 私有术语表 → 定制词库包，热加载不重启 |
| **源码买断** | 完整源码 + 商标授权，适合想自研的团队 |
| **技术支持** | 集成适配、性能优化、定制开发 |

### 联系

- **邮箱**：[你的邮箱]
- **微信**：[你的微信号]
- **GitHub Issues**：[提出需求](https://github.com/huibiancheng/dapengime/issues)（适合技术咨询）

> **个人用户**：本仓库开源版本永久免费，无需联系。商业授权仅针对企业集成、OEM 预装、源码买断等场景。

---

## 特性一览

### 输入方式

| 能力 | 说明 | 例子 |
|---|---|---|
| **全拼** | 完整拼音，词优先于字 | `nihao` → 你好 |
| **简拼** | 只打声母也出词，多长词就吃几个字母 | `nh` → 你好、`wsm` → 为什么、`zgrm` → 中国人民 |
| **混拼** | 前几个字打全拼、后面只打声母，两种打法不用切换 | `fenghl` → 风火轮、`zhongguor` → 中国人、`nihaom` → 你好吗、`pingpq` → 乒乓球 |
| **多音字全读音** | 523 个多音字的每个读音都入库，不存在“打 tan 出不来弹” | `tan` → 弹、`hang` → 行、`chong` → 重 |
| **词级读音** | 多音词用它在词里的真实读音，而不是拼单字 | `chongqing` → 重庆（不是 zhongqing） |
| **v 代 ü** | 与主流输入法一致，`v` 直接当 ü 用 | `lv` → 绿、`nve` → 虐、`lve` → 略 |
| **模糊容错** | 默认生效：整串没有被词完整覆盖时，按编辑距离 1→2→3 找回整词 | `fenghangling` → 凤凰岭（30 µs）、`beijng` → 北京 |
| **整句组句** | 切分和选词放进同一个 Viterbi 一起决策，再用 bigram/trigram 做 n-best 重排，一次上屏整句 | `jintianbangnizuodianshenme` → 今天帮你做点什么（1.6 ms） |
| **声母整句** | 整串只打声母，按词格 + beam 搜索直接解出一句话；全拼正常出词时不会抢占 | `wsm` → 为什么、`jintiantq` → 今天天气、`weishenm` → 为什么 |
| **表情输入** | 输入 `:` 进入表情检索，拼音/英文关键词匹配，空格上屏；数据来自 CLDR | `:weixiao` → ☺️、`:meigui` → 🌹 |
| **英文候选（可选词库）** | 下载 `eng.bin`（约 400KB，30119 词）后英文词进候选；不下载时英文输入没有候选，中文输入不受影响；下载后下一次按键自动载入，不用重启 | `code` → code、`github` → github |
| **声韵双拼（Android）** | 两页显式键盘，不用背字母映射：第一页按 QWERTY 排布 23 个声母（3 行 8+8+7），点声母后第二页只列它能拼的韵母；第 3 行末尾一个「空」键，点它进零声母韵母页（2 行 × 5 键） | `w`→`o` → 我、`zh`→`ang` → 张、点「空」→`ai` → 爱 |

### 中文排版

- **全角标点自动转换**：中文模式下 `, . ; : ? ! ( ) " '` 直接输出 `，。；：？！（）“” ‘’`，引号成对交替
- **标点不打断输入**：正在打字时按标点，先把候选上屏再接标点
- 可在 `config.json` 用 `fullwidth_punct` 关掉，改成纯西文标点

### 键位

| 键 | 作用 |
|---|---|
| 空格 | 上屏第一个候选，剩余拼音继续参与组词 |
| `1`–`9` | 选对应候选 |
| `-` `=` | 上一页 / 下一页（可在配置里换成任意键） |
| `PageUp` `PageDown` | 翻页，始终保留，不受配置影响 |
| `Tab` | 强制逐字上屏，不走词组 |
| `回车` | 已选字 + 剩余拼音原样上屏，适合中英混打 |
| `Esc` | 取消本次输入 |
| `` ` `` | 深度模糊：整串按编辑距离 ≤3 硬匹配（日常打错不用按，默认已容错） |

### 记忆与配置

- **用户词频本地学习**：同一个词选过两次才自动置顶（只选过一次只给中频词的权重，
  手滑一次不会永久钉死），双数组 Trie 存储，快照 + WAL 落盘
- **自动成词**：同一个输入里连着选两个字，自动拼成新词记住——`wukai` 词库只有
  「武凯/吴恺」，先选「五」再选「开」，下次打 `wukai` 第一位就是「五开」（2~4 字才学）
- **学词前先校验**：拼音键最多能切出几个音节，就必须能放下几个字。这道闸挡的是
  自动成词在边界情况下拼出来的垃圾条目（`neng → 能能用`），它一旦入库就会一直排在
  「能」后面；老版本已经存进去的同类条目在查询时被过滤掉，不用手清词库
- **拼音对不上的候选只上屏、不学词**：`ImeCandidate.pinyin_len` 为负数表示"这段
  拼音不是这个词的完整拼音"——词典前缀扩展（打 `kaifa` 看到的「开放」，真身是
  `kaifang`）、拼错纠正、模糊命中都属此类。不标记的话，选一次「开放」就会写成
  `kaifa → 开放`，下次打 `kaifa` 把它顶到第一位
- **`config.json`**：候选数、翻页键、全角标点开关，改完下次激活生效
- **Flutter 设置页**：一套 Dart 代码覆盖 Windows / Linux / Android / iOS / macOS

### 桌面集成（Windows）

- 托盘图标常驻任务栏**可见区**，不折叠进 `^` 里
- 右键菜单：配置 / 打开配置目录 / 开机自动启动 / 关于 / 退出
- 一键安装 exe：UAC 提权、写注册表、注册 TSF、卸载干净（含托盘点与自启项）

### 隐私与体积

**核心完全离线**——C++ 核心没有任何网络代码。词库 mmap 只读加载，用户词频只写本机文件。唯一的联网点是 Android 设置页的按需下载（英文词库），只从 GitHub Release 拉词典文件，不上传任何输入内容。

| 项 | 数值 |
|---|---|
| 词库 | 91.7 万词条 / 61.6 万拼音键 |
| 磁盘占用（v3） | `base.fst` 7.3 MB（含前缀热点索引 0.31 MB）+ `candidates.bin` 13.8 MB + `keys.bin` 10.0 MB（10 个运行时文件合计 48.7 MB，v2 为 77.1 MB） |
| 简拼索引 | `abbrev.bin` 4.7 MB，18.1 万键 / 49.5 万候选（回指候选表，含混拼校验用的拼音，7~20 字长词已收录） |
| 首字母单字表 | `initial.bin` 12 KB，26 个首字母 / 1414 个高频单字（声母整句的单字边） |
| 词级搭配表 | `word_bigram.bin` 4.6 MB，60 万条正 PMI 词对（20 个可商用中文语料共 19.404 亿字，补"中国\|人民"这类多字词歧义） |
| 三元搭配表 | `word_trigram.bin` 2.3 MB，30 万条正条件 PMI 三元组（只给整句 n-best 重排用，不进 DP） |
| 词频 unigram | `word_unigram.bin` 2.8 MB，36.2 万词（19.404 亿字语料重统，整句解码按 20% 权重折入词典词频） |
| 表情索引 | `emoji.bin` 0.5 MB，3781 个表情 / 2.9 万关键词（CLDR 中英文名 + 拼音） |
| 英文词库 | `eng.bin` 0.4 MB，30119 个英文词（SUBTLEX-US 字幕词频 Top 3 万 + 人工精选互联网/科技词）；不随安装包分发，从 Release 按需下载 |
| 查询延迟 | 逐键输入（`ImeSession`，39 段回归语料）p50 0.79 ms / p99 3.7 ms（性能档绑 P 核，含神经重排；power-saver 绑核 p50 1.44 ms / p99 6.6 ms，见下方逐键输入性能）；前缀查询 ~50 µs；模糊搜索 d=3 约 3 ms、d=5 约 12 ms（节点预算上限 30 万） |

### lite 版（精简构建）

同一份核心源码加 `-DDAPENGIME_LITE=1` 编译：不编入端侧神经重排（无需 onnxruntime）、
不加载词级/字级 ngram 表，安装包只带基础词库（简拼/表情索引可选）。
全拼/简拼/混拼/整句组句/用户词学习全部保留，只牺牲整句歧义消解的排序质量。
面向车机、工业 HMI、嵌入式终端与低配信创设备。

**两版实测对比**（同机 `taskset -c 2` 绑核，v0.2.1）：

| 指标 | 常规版 | lite 版 | 变化 |
|---|---:|---:|---:|
| deb 安装包 | 45.7 MB | **15.2 MB** | -67% |
| 常驻内存峰值（VmHWM） | 84.3 MB | **27.0 MB** | -68% |
| 逐键延迟 p50 | 1.30 ms | **0.67 ms** | -48% |
| 逐键延迟 p99 | 6.27 ms | **4.30 ms** | -31% |
| `ime_open` 热态 | 22.9 ms | **9.7 ms** | -58% |
| 引擎动态库依赖 | 43 个 | **7 个**（无 onnxruntime） | — |

完整口径、质量代价与复现命令见 [docs/LITE.md](docs/LITE.md)。
打包：`bash packaging/linux/deb/build-deb.sh --lite`，Android 侧 CMake 加 `-DDAPENGIME_LITE=ON`。

## 设计原则

1. **一份核心引擎，多个原生宿主**：核心是 C ABI 的静态库，Windows TSF / Linux IBus / Android IME / iOS 键盘扩展各自写薄壳调用。
2. **静态词典不可变**：`base.fst` 是最小化 DFA（DAWG），随程序发布，运行时 mmap 只读加载。
3. **用户词频本地可写**：用双数组 Trie（DAT）建本地词库，前缀可遍历、权重可原地改；快照 + WAL 落盘，不靠无限追加日志重放。
4. **核心完全离线**：C++ 核心没有任何网络模块。iOS 键盘扩展因此不需要申请"完全访问"权限；英文词库的按需下载只在 Android 设置页提供，其他平台把 `eng.bin` 放进词典目录即可。

## 候选排序

先分层，再打分；层间不跨比，避免 4 字成语被高频 2 字词挤掉。

1. 拼错纠正（仅整串没有被完整覆盖时）
2. 能成词的长段（段越长越靠前）
3. 同段长度的前缀扩展词（如 `kaifa` → 开放(`kaifang`)）
4. 首音节单字（最多 3 个，防止同质候选占满候选窗）

同层内的分数：

```
score = log10(词频 + 1)
      + 用户 bigram（上一个上屏词 → 当前候选）
      + 字级搭配种子（仅单字相邻，封顶）
      + 最近使用（最近 20 个上屏词）
```

词典精确键和用户词另有固定加成（10000 / 100000 = 精确命中 / 选过两次以上），
只选过一次的用户词是 10200 左右的中频词位置，压不过常见词；
上下文和最近使用只在同层近分候选之间翻转顺序。

## 词库来源（数据经 Release 附件分发，获取方式见「构建」一节）

| 数据源 | 内容 | 规模 | 许可 |
|---|---|---|---|
| [ksqsf/THUOCL-pinyin](https://github.com/ksqsf/THUOCL-pinyin) | 清华开放中文词库 + 词级拼音 + DF 词频 | 11 个分类，15.5 万条 | 见仓库 |
| [mozillazg/phrase-pinyin-data](https://github.com/mozillazg/phrase-pinyin-data) | 词级拼音（含多音词正确读音，如 重庆=chongqing） | 41.3 万条 | MIT |
| [rime/rime-essay](https://github.com/rime/rime-essay) | 通用高频词 + 权重（繁体，构建时转简体） | 44.3 万条 | 见仓库 |
| [mozillazg/pinyin-data](https://github.com/mozillazg/pinyin-data) | 单字拼音兜底（8105 简体字表） | 8105 字 | MIT |
| [subtlex-word-frequencies](https://www.npmjs.com/package/subtlex-word-frequencies)（SUBTLEX-US） | 英文电影字幕词频表（Brysbaer & Davis, 2011），英文候选排序用 | 7.4 万词（取前 3 万） | ISC（npm 包） |

转换后合并去重：**91.7 万条词条，61.6 万个拼音键**。

- 词级拼音优先（准确），单字表仅作兜底（权重 ×0.8 降权）。
- 繁体词已过滤（Rime 里 30 万条繁体词跳过），只保留简体输入法候选。
- 权重统一用 `log10(freq+1) × 100` 压缩数量级。

### 多音字（`data/polyphone.txt`）

`kMandarin_8105.txt` 每个字只给**一个**读音（弹 = dàn），所以最初整个词库里
只有 `dan 弹`，用户打 `tan` 一个字都出不来——不只是"弹"，所有多音字都缺另一半。

`tools/build_polyphone.py` 从 46 万条词级拼音里反推：把「词的字」和「词的音节」
对齐（字数必须等于音节数，46 万条里只有 3 条对不上），统计每个字实际出现过的读音。
词级拼音表存在少量对齐噪声（如「坚定地: jiān deng de」把「定」标成 `deng`），
所以每个读音还要过一遍 `pinyin_full.txt` 白名单：该字本来没有的读音直接丢弃
（共剔除 763 个非法对齐读音，例如「定」不再被当成 `deng`）。

```
弹  dan 417  tan 159      长  chang 1779  zhang 464
行  xing 2712 hang 353    重  zhong 1301 chong 513
```

得到 **523 个多音字**（只收出现 ≥2 次的读音，且必须通过白名单校验）。写入词库时：

- **单字**：主读音保持原权重，其余读音按占比定系数——
  占比 ≥10% 视作常用读音（不打折），否则 ×0.45。
  弹 tán 占 28% → 打 `tan` 时排第 2；说 shuì 占 0.4% → 打 `shui` 时排第 6 以后。
- **词组**：词级拼音表里没有的词（如「弹不出」），按各字读音组合展开最多 8 种，
  主组合权重 ×0.8、其余 ×0.62，所以 `tanbuchu` 也能出「弹不出」。

局限：单字的权重是**字频**，不是**每个读音各自的频次**（后者需要带词频的异读字典）。
所以高频字的次要读音会偏靠前，例如打 `ji` 时「给」排在「几/机/及」前面。
好在用户每选一次就会被 `ime_learn` 调权，用一段时间后会贴合个人习惯。

GitHub 直连不通时，用 `https://fastly.jsdelivr.net/gh/<owner>/<repo>@master/<path>` 下载。

## 目录结构

```
ime/
├── core/
│   ├── include/ime_core.h      # C ABI 接口（跨平台唯一契约）
│   ├── include/ime_fst.h       # FST 构建器与只读 reader (v3，兼容 v2/v1)
│   ├── include/ime_filemap.h   # 只读文件映射唯一封装（mmap / CreateFileMapping 收口）
│   ├── include/ime_config.h    # 用户配置：JSON 读取 + 跨平台数据目录
│   └── src/
│       ├── ime_fst.cpp         # DAWG 最小化 + mmap 加载 + 三种查询
│       ├── ime_user_trie.cpp   # 用户词库：双数组 Trie + 快照/WAL
│       ├── ime_config.cpp      # 极简 JSON 解析 + 默认值回落
│       ├── ime_emoji.cpp       # 表情索引：加载 emoji.bin + 关键词匹配
│       ├── ime_english.cpp     # 英文词库：加载 eng.bin + 前缀查询（可选，文件增删改热重载）
│       └── ime_core.cpp        # 候选表 + 用户词频合并 + 排序
├── tools/
│   ├── convert_lexicon.py      # 开源词库 -> 统一词典格式
│   ├── dictfmt.py              # v3 二进制格式的读写公共库（构建 / 迁移脚本共用）
│   ├── build_dict_v2.py        # 构建压缩 FST v3（Python，无需编译器）
│   ├── build_abbrev.py         # 构建简拼/混拼索引 abbrev.bin v3（nh -> 你好）
│   ├── extend_abbrev.py        # 往已有索引追加 7~10 字长词，不动老权重
│   ├── convert_abbrev_v3.py    # 把旧版 ABB2/ABBR 的 abbrev.bin 原地格式迁移到 ABB3
│   ├── build_initial.py        # 构建首字母单字表 initial.bin（声母整句单字边）
│   ├── build_bigram.py         # 从词库挖字级搭配种子，产出 bigram_seed.txt + 预编译 .bin
│   ├── build_word_bigram.py    # 从中文语料统计词级搭配 word_bigram.bin + word_trigram.bin（PMI / 条件 PMI，Python 参考实现）
│   ├── ngram_builder.cpp       # 同口径 C++ 加速版：19.4 亿字约 17 分钟（token 序列落盘流式读回），与 Python 版输出逐字节一致
│   ├── prep_corpus_text.py     # 把 LCCC / AISHELL 口语转写转成一行一段的纯文本
│   ├── prep_tieba_corpus.py    # 把百度贴吧 jsonl.zst 分片清洗去重成纯文本
│   ├── fetch_corpus.py         # 从 hf-mirror 流式抓 JSONL 语料（小说/新闻/社区/维基），按字数截断成纯文本
│   ├── fetch_hf_corpus.py      # 从 hf-mirror 流式抓 parquet/jsonl.zst 语料（知乎/网页/行业子库等）
│   ├── eval_ngram.py           # 在留出语料上评估 bigram/trigram 覆盖率（整体 + 频次分层）
│   ├── build_emoji.py          # CLDR 中英文名 -> emoji.bin（表情关键词索引）
│   ├── build_eng.cpp           # SUBTLEX 词频 + tools/eng_curated.txt 精选词 -> eng.bin（英文词库）
│   ├── verify_format_v2.py     # 模拟 C++ reader 验证三种查询
│   ├── check_builders.py       # Python/C++ 双构建器输出逐字节一致性检查（内置 .5 舍入边界用例）
│   ├── verify_manifest.py      # 校验 data/ 与 manifest.json 逐文件一致（size + sha256）
│   ├── build_dict.cpp          # C++ 构建器（与 Python 格式一致）
│   ├── dict_query.cpp          # 命令行查询：--exact / --phrase / --sentence / --split
│   ├── bench_*.cpp             # 性能基准：模糊、整句、启动、逐键输入（ImeSession）
│   └── build_dict.py / verify_format.py   # 旧版 v1 工具（保留参考）
 ├── test/
│   ├── test_regress.cpp        # 回归测试：把真实踩过的坑固化成断言（437 条）
│   ├── run_tests.bat           # Windows 一键：编译并跑全部 C++ 测试 + 清单/构建器检查
│   ├── run_tests.sh            # Linux / macOS 同上（含 Android 侧 Java 用例）
│   ├── run_android_tests.sh    # Android 侧纯 Java 逻辑测试（javac + java，不需要模拟器）
│   ├── android/                # 平台侧用例：回退键行为 + 双拼键位表
│   ├── test_core.cpp           # 命令行交互工具（也作引擎冒烟测试跑）
│   ├── test_learn.cpp          # 学词链路测试（带断言）
│   ├── test_user_trie.cpp      # 用户词库快照/WAL 测试
│   ├── test_config.cpp         # 配置模块自检
│   └── test_english.cpp        # 英文词库：合成 fixture + 真实 eng.bin 端到端（89 条断言，含中英混输）
├── data/
│   ├── thuocl/*.csv            # THUOCL 原始词库（11 个分类）
│   ├── large_pinyin.txt        # 词级拼音表
│   ├── pinyin_full.txt         # 全量单字拼音表
│   ├── essay.txt               # Rime 通用词库
│   ├── lexicon.txt             # 转换后的统一格式词库
│   ├── base.fst                # 压缩 FST 结构 v3 + 前缀热点索引（7.5 MB）
│   ├── keys.bin                # 哈希索引 + 前缀压缩块 v3（10.4 MB）
│   ├── candidates.bin          # 候选词表 CAN3（14.4 MB）
│   ├── abbrev.bin              # 简拼索引 ABB3，回指候选表（4.7 MB）
│   ├── initial.bin             # 首字母单字表（声母整句用，12 KB）
│   ├── bigram_seed.bin         # 字级搭配种子（2.8 MB）
│   ├── word_bigram.bin         # 语料统计的词级搭配表（4.8 MB，60 万条）
│   ├── word_trigram.bin        # 语料统计的三元搭配表（2.3 MB，30 万条，n-best 重排用）
│   ├── word_unigram.bin        # 语料统计的词频表（2.8 MB，36.2 万词，整句解码用）
│   └── eng.bin                 # 英文词库（可选，0.4 MB，30119 词；Release 附件 dicts-eng-1）
├── platforms/windows/
    ├── tsf_ime.cpp             # TSF COM 外壳：输入处理 + composition + GDI 候选窗
    ├── tsf_ime.def             # DLL 导出表
    ├── test_tsf.cpp            # COM 冒烟测试（不注册系统输入法）
    ├── build_ts.bat            # MinGW 一键构建 + 生成安装脚本
    └── build/                  # 输出：ime_tsf.dll + 三个词典文件 + 安装脚本

├── platforms/linux/ibus/
│   ├── engine.cpp              # IBusEngine：拼音 buffer / 候选 / 上屏 / 用户词频
│   ├── dapeng.xml.in           # IBus 组件描述（引擎名 dapeng）
│   └── build.sh                # 构建并安装到 ~/.local（无需 root）
│
├── platforms/macos/
│   ├── src/DapengInputController.mm  # IMK 输入控制器：拼音 buffer / 候选 / 上屏
│   ├── Resources/Info.plist          # IMK 组件声明
│   ├── build.sh                      # 构建 DapengIME.app
│   └── install.sh                    # 安装到 ~/Library/Input Methods
│
├── platforms/ios/
│   ├── project.yml                   # XcodeGen：宿主 App + 键盘扩展两个 target
│   ├── Shared/DapengBridge.mm        # ObjC++ 桥：Swift 调 ime_core
│   ├── DapengKeyboard/               # UIInputViewController 键盘（Swift）
│   ├── HostApp/                      # SwiftUI 启用引导 + 试打
│   └── prepare_data.sh               # 复制词库到扩展资源目录
│
├── apps/settings/              # Flutter 设置页（Windows/Linux/macOS/Android/iOS）
│   ├── lib/src/config.dart     # 配置模型（与 ime_config.cpp 逐字段对应）
│   ├── lib/src/config_store.dart  # 路径推导 + JSON 读写
│   ├── lib/src/pages/          # 设置页 UI（桌面 + 安卓嵌入两个页面）
│   └── build_windows.bat       # 构建并复制到 release/settings
└── apps/settings_embed/        # 安卓嵌入薄壳（Flutter module，path 依赖复用 apps/settings）
```

## 词典格式：v2 结构压缩，v3 紧凑编码

### v2：为什么压缩率从 0% 提到 75.9%

v1 把候选表偏移当 value 存在终止节点上。因为每个拼音词的偏移都不同，终止态签名全不一样，DAWG 无法合并任何节点——117 万 trie 节点原样落盘（27 MB）。

v2 的关键改动：**FST 只存结构（`is_final` + 转移），value 移到独立的排序 key 数组**。

```
查询：拼音串 -> FST 走到终止态 -> DFS 重建完整 key -> 查 keys.bin 得候选表偏移
```

签名变成 `(is_final, 转移表)`，与具体 value 无关，结构相同的后缀可以合并：

| | 节点数 | 文件大小 |
|---|---|---|
| trie（未压缩） | 1,173,479 | — |
| v1（value 在节点） | 1,173,479 | base.fst 27 MB |
| v2（结构 + 独立 value） | 283,081（压缩 75.9%） | base.fst 6.7 MB（旧口径） |

`zhong` / `wang` / `zhang` 的 `ang` 后缀在 v2 里确实复用了同一条 `g→终态` 路径。

### v3：9 个运行时文件 77.1 MB → 42.3 MB（-45%；2026-12-22 扩充 ngram 并加入 unigram 后为 50.5 MB）

v2 每个结构字段都按 4/8 字节对齐存，大文件里"能压但没压"。v3 把每份文件都换成按实际取值范围编码的紧凑布局，读端仍全部 mmap 零拷贝：

| 文件 | v2 | v3 | 主要改动 |
|---|---|---|---|
| `base.fst` | 12.55 MB | 7.50 MB | 状态表拆成 `begin(u32)` + `flags(u16: 终止位 + 弧数)`；弧改 `target(u32)` 数组 + `label(u8)` 数组，去掉 3 字节对齐填充；尾部可选 IPFX 前缀热点索引（0.33 MB，见下） |
| `keys.bin` | 20.47 MB | 10.40 MB | 二分数组（key bytes + u64 value）改为开放定址哈希表（负载 75%（cap = n + n/3 + 1））+ 每 16 个相邻 key 一块的前缀压缩块；value 降为 u32 |
| `candidates.bin` | 19.82 MB | 14.40 MB | `CAN3`：块头/词长 `u8`（255 转义 u32）、权重定点 `u16=round(w*32)`、偏移 24 位（文件 ≥16 MB 自动升 32 位） |
| `abbrev.bin` | 18.11 MB | 4.74 MB | `ABB3`：不再重复存词和拼音，改为 `ref=(key 序号<<8)|ordinal` 回指候选表，权重同样定点 u16；499,618 条候选 100% 可回指 |
| `word_bigram.bin` | 1.66 MB | 4.58 MB | `WDBG v2`：48 位 FNV-1a 哈希 + 定点 u16 分数（8192 倍），8 字节/条，二分查找；60 万条 |
| `word_trigram.bin` | 1.16 MB | 2.29 MB | `WDTG v2`：同上，48 位哈希 + 定点 u16 条件 PMI；30 万条 |
| `word_unigram.bin` | — | 2.76 MB | `WUNI v2`：同上格式，score = log10(语料出现次数)；36.2 万词，整句解码折入词典词频 |
| 合计（10 个运行时文件） | 77.1 MB | 50.5 MB | `tar.xz -9e` 约 20.5 MB，zip -9 约 27.0 MB |

读端（`core/src/ime_fst.cpp`、`ime_core.cpp`）向后兼容：旧版 `IMEF v2`、`IKEY v1 / 无 magic`、`CAND`、`ABB1/ABB2`、`WDBG/WDTG v1` 仍可打开；新构建工具统一写 v3。权重/分数定点化对排序无可感知影响（`*32` 误差 ≤ 1/64，`*8192` 误差 ≤ 1/16384）。

## 二进制格式（v3，小端，可 mmap）

### base.fst

```
[FstHeader 24B] magic 'IMEF' / version=3 / num_states / num_arcs / start_state / reserved
[u32 state_begin[num_states]]   每条弧目标数组/标签数组的起始下标（弧紧密连续）
[u16 state_flags[num_states]]   bit15=is_final，低 15 位=arcs_count
[u32 arc_target[num_arcs]]
[u8  arc_label[num_arcs]]
[IPFX 前缀热点索引，可选]        偏移存在 reserved 里（0 = 无，旧文件照常可读）
```

IPFX 只覆盖子树 key 数 > 256 的高频前缀（当前 1109 个，深度 ≤ 8），
`FstReader::prefix` 命中时二分索引直接取候选、不再 DFS 整棵子树；
索引缺失或未收录的前缀回退 DFS，并截断到 `kPrefixScanCap = 4096` 个 key：

```
[u32 magic 'IPFX'=0x58465049][u32 version=1][u32 count][u32 reserved=0]
[u32 entry_offset[count]]        相对 IPFX 起点，按前缀字典序升序
entry: [u8 plen][prefix bytes][u8 n][u32 candidate_offsets[n]]
```

每个前缀取权重最高的 128 个 key（前缀长 ≤ 2）或 64 个 key（更长），
短前缀额外保留 64 个「单字权重最高」的 key（否则 `zh` 的 中/这/着 会被
`zhongguo` 这类高频整词挤出榜单），再确保精确 key 自身在列。
Python（`dictfmt.py`）与 C++（`FstBuilder::save`）构建器产出字节级一致。

### keys.bin

```
[u32 'IKEY'][u32 version=3][u32 n][u32 cap][u32 block_size=16][u32 nblocks]
[u32 slots[cap]]              开放定址：0=空，否则 key 下标+1，fnv1a32(key) % cap 起线性探测
[u32 block_offsets[nblocks]]
blob: 每块 ≤16 条，每条 [u8 prefix_len][u8 suffix_len][suffix bytes][u32 value]
```

key 仍按字典序排列；`lookup()` 先哈希定位 slot，再在所属 16 条块内做前缀解码拿到 key bytes 与 value。`key_at_index()` 供 abbrev 回指按序号取拼音。

### candidates.bin

```
[u32 'CAN3'][u32 count][u32 off_bytes(3|4)]
[offsets: count x off_bytes]
blob: 块 [u8 n]（n==255 时跟 u32），
      每条 [u8 len]（len==255 时跟 u32）+ UTF-8 word + [u16 weight=round(w*32)]
```

偏移是文件内绝对字节偏移，块和词条都按权重降序排列，`ordinal` 即词条在块内的下标。

### abbrev.bin

```
[u32 'ABB3'][u32 count][u32 off_bytes(3|4)]
[offsets: count x off_bytes]  按简拼 key 字典序
块: [u8 keylen][key][u8 n]（n==255 时跟 u32）
    n x { [u32 ref], [u16 weight=round(w*32)] }
ref = (keyidx << 8) | ordinal_in_candidates_block
```

### word_bigram.bin / word_trigram.bin / word_unigram.bin

```
[u32 magic 'WDBG'/'WDTG'/'WUNI'][u32 version=2][u32 count]
count x { u8 hash48[6]（FNV-1a64 低 48 位，小端）; u16 qscore=round(score*8192) }
```

按 `hash48` 升序，二分查找；读端一次 8 字节加载同时取 hash 与分数，避免跨块解包开销。

## 查询模式（C ABI）

| 模式 | 说明 |
|---|---|
| `IME_QUERY_PREFIX` | 前缀查询，输入法默认：输入 `zhong` 返回 `中/种/重/中文/中国...` |
| `IME_QUERY_EXACT` | 精确查询：只返回完整拼音对应的候选 |
| `IME_QUERY_FUZZY` | 模糊查询：编辑距离 ≤ max_edit 的所有候选（DAWG 上跑 Levenshtein DP，max_edit 上限 3） |
| `ime_query_abbrev` | 简拼查询：`nh` → `你好`、`zg` → `中国`、`wsm` → `为什么` |
| `ime_query_mix` | 混拼查询：`fenghl` → `风火轮`、`zhongguor` → `中国人` |
| `ime_query_abbrev_sentence` | 声母整句：首字母词格 + beam，`wsm` → 为什么、`zgrm` → 中国人民 |
| `ime_query_correct` | 拼错纠正：整串只出单字时按编辑距离找回整词，`fenghangling` → `凤凰岭` |
| `ime_query_sentence` | 整句组句：字母级 DAG + Viterbi，`womenmingtianxiawu` → 我们明天下午 |

### 平台接入约定（所有外壳必须一致）

核心只有一套算法，合并策略也必须在核心内固定，否则就会出现某个平台长声母词
打不出来的问题（Windows 曾漏掉声母整句、Android 曾漏掉整句）。所有外壳**只调
一个入口** `ime_query_unified`，禁止各自拼装候选：

1. `ime_query_abbrev_sentence`：纯小写字母时调用，整串成词的候选置顶。
   一个词里每个音节都可以「打全拼」或「只打声母」任意组合
   （`jiefj` / `zmeban` / `zenmban` / `yhou` 都能出词），`zh` / `ch` / `sh`
   是双字母声母、按整体匹配（`ceshyl` → 测试用例）。核心用音节切分搜索
   + 候选拼音逐音节校验，有搜索上限，不做规则的逐个穷举
2. `ime_query_sentence`：字母串整句组句
3. `ime_query_phrase`：整词候选
4. `ime_query_mix`：混拼兜底（前缀全拼 + 后缀声母）

`ime_query_unified` 内部按 1→4 顺序合并、按词去重，最多返回 `max_results` 条；
纯小写字母才尝试 1/2/4，其它输入只走整词。上屏时整串字母输入调用
`ime_learn_abbrev_sentence`，其余调用 `ime_learn`。合法全拼由核心的
`CanSplitAll` 守卫返回 0，外壳不需要自己判断「是不是全拼」。

### 简拼（只打声母）

`abbrev.bin` 是独立索引：`build_abbrev.py` 把词键 `nihao` 按音节切开、每音节取首字母
得到 `nh`，再按词权降序每键存最多 64 条，v3 不再重复存词，用 `ref` 回指候选表（4.7 MB / 18.1 万键 / 49.5 万候选）。
基础索引只收 2~6 字词；7~20 字的长专名（中华人民共和国、中国人民解放军）
由 `extend_abbrev.py` 增量追加，**不重排老词权重**——全量重建会因词频语料不同
让「你好」这类老词权重整体掉三成，排序回归。

- 候选的 `pinyin_len` 等于**该词字数**，也就是"消耗几个声母"，所以 `nhm` 选中 `你好吗`
  一次吃完三个字母，`nh` 选中 `你好` 后剩下的还能继续拼。
- 输入法侧的插入条件是「纯小写字母就尝试」：`nh`、`zg` 这种不是合法拼音的输入全拼
  本来就是 0 条，简拼直接顶上；`dao`、`nihao` 这类合法全拼由核心守卫返回 0，
  不会掺进「蛋糕偶」这种简拼噪声。
- 单字母不查（一个声母对应上万词，只会污染首屏）；单字不做简拼。

### 混拼（前几个字打全拼，后面只打声母）

`fenghl` → 风火轮、`zhongguor` → 中国人、`nihaom` → 你好吗、`woxih` → 我喜欢。

前缀允许只有一个完整音节：`pingpq` = `ping` + `p` + `q` → 乒乓球。但整串本身
能完整切成合法拼音时（`dao`、`nihao`）不走混拼/声母整句，否则 `dao` 会被拆成
`da|o`，冒出「蛋糕偶」这类候选——没有手动输入 `'` 就不该强制断音节。

索引格式里每个候选多存一份**连写拼音**（`py`），混拼查询就退化成三步：

1. 取输入里最长的"能完整切成音节"的前缀（`fenghl` → `feng`，剩余 `hl`）
2. 把前缀的每个音节取首字母，接上剩余声母，得到简拼键（`f` + `hl` = `fhl`）
3. 查 `abbrev.bin`，再用候选自带的 `py` 校验 `py` 是否真以 `feng` 开头

第 3 步的校验是必须的：`beij` 折出的键是 `bj`，而 `bj` 下还有「比较」(bijiao)、
「笔记」(biji)，靠 `py` 前缀比对才能只留下 `bei` 开头的词。

**为什么不用 FST 前缀遍历**：最直观的做法是查 `feng` 前缀拿到全部词键、逐条切音节比对，
但 `feng` 子树有上万条，实测 29 ms（`xian` 前缀 61 ms），打字会明显卡顿。折成简拼键后
一次查询只要 7~33 µs，快约 1000 倍。

两个细节：

- 前缀的音节切分可能不唯一（`fangan` 可切 `fang`+`an`，也可切 `fan`+`gan`；`xian` 可切
  `xian`，也可切 `xi`+`an`），每种切分折出的简拼键不同，全部试一遍（上限 8 种）。
  这里仍然枚举**所有**合法切分：简拼只管把键折出来，出不出词由候选校验决定，
  和下一节"一个合法音节不许再拆"是两件事——那条规则管的是出词，不管折键。
- 整串本身就是合法拼音时直接返回 0（`xiexie` 能被切成 `xiexi`+`e` 而误命中「谢谢」），
  交给全拼路径，避免打乱全拼的排序。

### 声母整句（整串只打首字母，直接解出一句话）

`wsm` → 为什么、`nhma` → 你好敏感、`jintiantq` → 今天天气、`weishenm` → 为什么、
`zhongguorm` → 中国人民。

`ime_query_abbrev_sentence` 把输入看成一串**声母位置**，在位置上建词格：

1. 每个区间 `[i, j)` 尝试两类边：
   - **纯声母**：`j-i` 个字母直接查 `abbrev.bin`（`wsm` → 为什么）；
     单个字母查 `initial.bin` 的单字表（`m` → 没/吗/们…）。
   - **混打**：区间前缀是完整拼音、后缀是声母时（`weishenm` = `wei|shen` + `m`），
     折成声母键 `wsm` 查索引，再用候选自带的拼音校验前缀确实按全拼出现。
     前缀可以只有一个音节（`pingpq` = `ping` + `p` + `q`）；但整串本身是合法
     拼音时（`dao`/`nihao`）不进入声母整句，避免拆成 `da|o`。
     混打只在"这一段正好吃到输入末尾"时启用，避免句子中间凭空多出切法。
2. 每个位置保留分数最高的 64 条状态（beam），必须完整消耗输入；
   一个字母区间只能出该字数（或用户学过的整串）的词。
3. 打分与全拼整句同一套：`log10(词频) − 段成本 3.8 + 长度奖励 0.35/字
   − 单字罚（全拼 1.2 / 声母整句 2.0）− 附着助词罚 0.8`，再加用户 bigram 上下文与最近用词 0.35。
4. **最全匹配必得最高分**：整串恰好被一个词吃完（纯声母或混打折叠均可）时，
   直接给固定最高分 `100 + log10(词频)`，用户词库、上下文的加分都压不过它：
   `zhrmghg` → 中华人民共和国，`lixg` → 理想国，`rensqhlyx` → 人似秋鸿来有信。
   这种情况下**只留整词候选**（`wm` 的我们/文明/完美/外面都留），不再给"拆成
   几段"的备选——`rmjfj` 已经命中 人民解放军，就不能再拿 人们 + 解放军 拼一个
   词库里没有的 人们解放军 出来。没有整词命中的输入（`nhma`、`wsmz`）才保留
   至少 2 条多段备选供改选；学词时会关闭这条规则，仍按词拆分来记 bigram。

`initial.bin` 只有 12 KB（26 个首字母 × 最高频 64 个单字，由
`tools/build_initial.py` 从 `lexicon.txt` 生成），缺文件时自动跳过单字边，
只保留多字词路径，不影响全拼/简拼。

**上下文特征只有 bigram + 稀疏三元**：仓库里有四套搭配数据（用户自己学的词对、语料统计的
正 PMI 词对 60 万条、三元条件 PMI 30 万条、词库内部字级种子）。词对和字级种子进 DP
打分（按上限封顶），三元组只给整句 n-best 重排用；没有概率化与 backoff，所以不把它叫作
统计语言模型。`wsm → 为什么` 这类高频词很稳，未命中就退回纯词频。
接线方式是"候选合并"：外壳在词组候选为空或前几条全是单字时才调用，正常全拼
输入不会被整句抢占。

### 音节切分：一个合法音节不许再拆（`xi'an` 才切成两个）

拼写串要先切成音节，才能判断"这段拼音该出几个字的词"。切分只有两条规则：

1. **最长匹配**：`qie` → `qie`，`fangan` → `fang`+`an`，`xianzai` → `xian`+`zai`。
2. **整串本身是合法音节时，不许再拆**：`xian` 只当一个音节（先/线/县），
   `qie` 只当一个（切/且/妾）。要切成两个音节，必须用单引号显式写出来：

| 输入 | 切分 | 结果 |
|---|---|---|
| `xian` | `xian` | 先、线、县、现… |
| `xi'an` | `xi`+`an` | 西岸、西安、锡安… |
| `qie` | `qie` | 切、且、妾、茄… |
| `qi'e` | `qi`+`e` | 企鹅、弃恶、齐娥… |
| `woyaoxian` | `wo`+`yao`+`xian` | 我要先 |
| `woyaoxi'an` | `wo`+`yao`+`xi`+`an` | 我要西岸 / 我要西安 |

第二条是中文输入法的通行约定，也是"打对就要出对"的前提。没有它的时候，
`西安`/`企鹅` 在词库里的键就是 `xian`/`qie`（音节边界不入库），跟「先」「切」
共用一个键，只靠词频分不开——`woyaoxian` 的整句首选会变成「我要西岸」，
`woyaoqi'e` 要「我要企鹅」得靠词频碰运气。

单引号只参与切分，不进词典：查词前会被去掉（`xi'an` 查的键就是 `xian`），
组句的 DAG 建在音节网格上，一条边覆盖几个音节就要求词是几个字。
`pinyin_len` 仍按字母数算，所以选完词后剩下的拼音不会多出一个 `'`。
带 `'` 的输入不走进拼错纠正——边界是用户自己指定的，不该再被编辑距离改写。

### 拼错纠正（默认生效，不用按键）

打 `fenghangling` 时，整串恰好能切成 `feng`+`hang`+`ling` 三个合法音节，全拼路径于是
给出「封航」+「风/封/峰/凤」——看着有候选，但「封航」只吃掉了前 8 个字母 `fenghang`，
末尾的 `ling` 谁都没管。`ime_query_correct` 就是冲这个来的：**整串没有任何词完整吃掉
输入时，按编辑距离找回整词**，取最好的 5 条压在候选最前面。

| 输入 | 纠正结果 | 说明 |
|---|---|---|
| `fenghangling` | 凤凰岭 | 漏了 `huang` 的 u，d=1 |
| `fenghanglin` | 凤凰岭 | 少两个字母，d=2 |
| `beijng` | 北京 | 音节内部漏字母，`jng` 不是任何音节前缀 |
| `renmmin` | 人民 | 多打一个 m |

判定"整串被吃干净"看的是候选的 `pinyin_len`：`feng`+`hang` 的「封航」只消耗 8 个字符，
不算覆盖；`nihao`→你好 5/5、`kaifa`→开发 5/5、`xianzai`→现在 7/7，才算。所以正常输入
一个字节都不会多扫（`eng->fst.exact()` 直接返回 0），候选里也一个模糊词都不掺——
**能用对的拼音就用对的**。

只有整串没被吃干净时，才按两层给候选：

1. **模糊纠正命中的整词，最多 5 条**（按编辑距离 → 权重排好）
2. **原本的精确结果**：部分词 + 首音节单字，用户想逐字打时照样能用

```
fenghangling → 凤凰岭 风篁岭 | 封航 风 封 峰 疯 凤 …
beijng       → 北京 背景 北境 倍镜 贝经 | 被 北 背 倍 …
```

另外三道门槛保证它只在"真打错"时说话：

1. **整串不能是词典里已有的键**——`nihao`、`zhongguo` 直接返回 0，连扫都不扫。
2. **末尾半音节必须是音节前缀**——`fenghangl` 的 `l` 能长成 `ling`，判定为"还在打字"，
   不纠正；`beijng` 的 `jng` 长不成任何音节，才是打错。打字过程中候选不会乱跳。
3. **命中词的字数必须等于音节数**——3 音节的输入只收 3 字词，`fenghangling` 不会被
   "分光镜/凤凰亭"这类杂项塞满。

纠正在 `ime_query_phrase()` 内部完成，所以 Windows / Android / iOS 一套逻辑，不必各自
判断；编辑距离按 1→2→3 递进，前一级有结果就停：d=1 实测 30 µs，d=2 约 0.1~0.5 ms，
d=3 只在完全打不出东西时兜底。编辑、插入、删除各记 1 次，是标准 Levenshtein。

### 整句组句（Viterbi + n-best 重排）

`ime_query_phrase` 负责把候选按「从开头起能成词的段」排好——段越长越靠前，`lajixiang`
给的是 垃圾箱 / 垃圾 / 啦拉喇辣…，剩下的交给用户一段段选。整句组句把这个
决策一次做完：**切分和选词放进同一个 Viterbi，一次给出整句**，按一次空格就上屏。
输入上限从 32 字母放宽到 **64 字母**（约 20~30 字整句），词组 DP 的 `kNunitMax`
同步放宽；词频取 `word_unigram.bin`（语料重统）与词典权重的 20/80 折中。

难点在于拼音串本身的切分歧义——`women` 可以是 `wo|men`（我们），也可以是 `wo|meng`
（我猛）；`zhejianshi` 可以是 `zhe|jian|shi`（这件事），也可以是 `zhe|ji|an|shi`
（这吉安是）。所以 DAG 建在**字母**上，不建在音节上：

```
节点 = 字母位置 0..L
边   = 从 i 到 j，对应「这段拼音恰好是一个 n 字词」
       约束：拼音串 i..j 必须能切成恰好 n 个完整音节
```

`women` 的 `wo|men` 和 `wo|meng` 都保留成边，让打分去选；`wom` 切不出音节，永远不成边。

打分（`ime_core.cpp` 顶部常量）：

```
每段 = log10(词频) − 3.8（段成本） + 0.35×(字数−1)（长度奖励）
       − 1.2（若为单字） − 0.8（若为的/了/着这类附着助词）
       − 低于词频门槛的降权 + 上下文加分
整句 = Σ 每段
```

几个参数都是踩出来的，不是拍的：

- **段成本 3.8**：让「用词」优于「逐字」。单字 log 字频约 4.0，扣掉成本还剩正分，
  不压住的话任何句子都会退化成全单字（实测「下午」被拆成「下无」）。
- **单字惩罚 1.2**：补「字频 vs 词频」的量纲差。单字权重来自字频（作为构词成分也算），
  多字词来自词频，两者不能直接相加。
- **附着助词再罚 0.8**：「的」字频 5.35，扣完段成本还净赚 1.35，不单独罚的话
  「几点了」会被拆成「给的按了」。
- **词频门槛 4.3、按字数分档**：词库里有大量「吉安/青帮/奇案」这种低频词，
  段成本优势会让它们盖过常用单字组合（「明天见」→「明天吉安」）。
- **用户词的权重不能当词频用**：用户词库里每条词的权重是 `100000 + log(次数)`
  （次数 ≥ 2 时；只选过 1 次是 10200 左右的中频词权重），
  那是「排在所有系统词前面」的排序常数。直接除以 100 会变成 900 分，一句里只要
  出现一个学过的字就永远赢——实测 `jintianbangnizuodianshenme` 会出
  「今天帮你做的按什么」，因为「的」「按」都被学成过单字。所以组句**回词典重取词频**
  （`DictLogFreq`），查不到（纯自造词）才给中性值，学过的再加 0.2。
  否则用户打字越多，输入法反而越不准：带 406 条用户词时准确率一度从 86% 掉到 67%。

**上下文**分四层，前三层在 `ContextBonus` 里（进 DP，按上限封顶），第四层只在整句 n-best 重排里用：

1. **用户 bigram**（`%LOCALAPPDATA%\DapengIme\bigram.txt`）：整句上屏时按同一套切分
   拆成词序列，逐对记录。纯本地，用一段时间后贴合个人表达。
2. **词级搭配**（`word_bigram.bin`，4.8 MB）：构建期用可商用开源中文语料（LCCC/AISHELL 口语 + 贴吧 + 维基 + 新闻 + 网络小说 + 知乎 + 通用网页/教育/医疗/游戏/影视/体育/生活行业/史书，共 19.404 亿字）
   统计相邻词对的 PMI（点互信息），按共现次数收缩后只保留正搭配（60 万条）。运行时
   mmap + 二分查找，命中加分、未命中不加不减。它补的是
   字级种子管不到的地方——`zgrm` 的「中国\|人们」和「中国\|人民」都是合法切分，词频只差
   0.54，靠「中国→人民」的语料搭配把后者顶到首位。文件缺失时这一层自动跳过。
3. **字级搭配种子**（`bigram_seed.bin`，随词典发布 2.8 MB）：从词库内部相邻字统计——
   「这时候/这时」给 (这,时) 投票，「这是/你这是/因为这是/这是秘密」给 (这,是) 投四票。
   只用在「两个都是单字」的相邻位置且封顶 0.8：放开成任意词对会出事，词库挖出的字对
   天然是词内搭配（西+安、机+电），拿去给多字词加分就会把「现在」拆成「西安在」。
4. **三元搭配**（`word_trigram.bin`，2.3 MB，30 万条）：相邻三个词的条件 PMI
   （`log10(c_abc·c_b/(c_ab·c_bc))` = `P(c|a,b)/P(c|b)`），**只给整句 n-best 重排用**。
   DP 每条边只看得到前一个词，「现在\|几点\|了」这种要看三个词才定的错，只能等整句
   解完再补分。文件缺失时重排退化成只用二元搭配。

**K-best** 有三处必须做对，否则「另一种断句」根本出不来：

1. **每个词在同一位置保留 2 条前驱**，不是只留最优那条。`zheshiwodezeren` 的
   「这是我的责任」和「这时我的责任」结尾都是「责任」，只留最优前驱就会把前者整个删掉，
   K-best 退化成「只换最后一个词」。
2. **同一文本只留最高分**。`做点什么` 既是一个整词，也能切成 `做|点|什么`，两条路径
   拼出来的句子一模一样；按「先到先留」去重，先遍历到的那条往往分数更低，
   于是「今天帮你坐垫什么」赢了「今天帮你做点什么」。
3. **差 1.8 分以上就不要**。备选断句低于最优 1.8 分基本是靠 的/按 硬凑出来的病句，
   留着只会让候选窗塞满垃圾；真歧义（吃饭吧/吃饭把、这是/这时）差值都在 0.1~0.4。

另外，**少于 3 个字不算句子**直接不返回：`wukai` 会被解成「舞慨」，插到候选最前
就把词组路径排好的「五开」挤到后面去了。

**n-best 重排**：Viterbi 解完、按文本去重之后，对保留下来的完整候选句再算一遍
`SentenceContextScore`（`DecodeSentence` 与 `DecodeInitials` 两处都接）：

- **词对用未封顶分数**：直接取 `PairContextOf` 的 `.score`，把 DP 里被
  `kSentWordMax = 2.2` 削掉的那部分放回来（只剩几条完整句子在比，不怕一条高 PMI 带偏）；
- **三元搭配**：查 `word_trigram.bin`，命中加条件 PMI 分（单条封顶 1.6）；
- **两项都按平均到每个相邻位置加，不求和**：候选覆盖的输入相同，但切出的词数不同，
  求和会让「词多 / 边多」本身变成加分项，把段成本先验顶掉。

重排只换最终名次、不改 DP 裁剪，所以不会把好路径选丢；声母整句同样过一遍。权重：
`kRerankPairW = 0.45`、`kRerankTriW = 0.60`。实测原 21 句里错的三个例子现在都首位正确：

| 输入 | 重排前 | 重排后 |
|---|---|---|
| `xianzaijidianle` | 现在机电了 | 现在几点了 ✓（三元 `现在\|几点\|了` 命中） |
| `mingtianjian` | 明天吉安 | 明天见 ✓（词对 `明天\|见`） |
| `zheshiwodezeren` | 这时我的责任（第 2 条是「这是」） | 这是我的责任 ✓（词对 `这是\|我的`） |

局限：三元表按体积上限保留 30 万条（词频前 10 万词参与、`--tri-min-count 4`），没有 backoff
和概率归一，也不进 DP——跨多词的长距离歧义、低频词搭配还是覆盖不到。19.404 亿字语料
上留出集（LCCC valid，60.5 万字）bigram 整体命中率 53.09%（≥5 次 92.20%），trigram
整体 14.57%（≥5 次 88.27%）。再往上走得继续扩语料（尤其口语）或引入本地小模型重排。三条例子的断言在
`test/test_regress.cpp` 的 `TestSentence` 里，顺手挡住了 「有 bigram 没 trigram 也能过」 的退化。

耗时（`tools/bench_sentence.cpp`，含取候选、DP、回溯、重排）：

| 长度 | 例子 | 平均 | 最坏 |
|---|---|---|---|
| 短句 2~3 词 | `nizaiganma` | 0.47 ms | 1.0 ms |
| 中句 4~5 词 | `zheshiwodezeren` | 0.72 ms | 1.0 ms |
| 长句 8 词 | `womenmingtianxiawusandiankaihui` | 1.25 ms | 2.0 ms |

调打分参数时设 `DAPENG_SENT_DEBUG=1`，会打印每条边（区间、词、词频、分数）
和每条候选路径的总分。

### 模糊查询性能（47.8 万 key / 40 万状态，含取候选、合并、排序）

按 `` ` `` 进入深度模糊：整串按 d ≤ 3 硬匹配，不看"全单字"条件；整串切不出合法音节时
也会自动兜底跑 d = 3 以免候选窗空着。日常打错不用按这个键，上面的拼错纠正已经在跑。

| 输入 | d=1 | d=2 | d=3 | d=4 | d=5 |
|---|---|---|---|---|---|
| `nihap` | 0.25 ms | 1.14 ms | 3.57 ms | 7.21 ms | 13.01 ms |
| `wenti` | 0.06 ms | 0.48 ms | 3.13 ms | 6.96 ms | 12.11 ms |
| `zhongguo` | 0.08 ms | 0.44 ms | 1.87 ms | 6.23 ms | 12.68 ms |
| `haibushi` | 0.04 ms | 0.32 ms | 1.67 ms | 5.78 ms | 12.30 ms |
| `qiyoucili` | 0.02 ms | 0.19 ms | 0.96 ms | 3.19 ms | 8.43 ms |

三个关键优化（相对最初实现，d=3 快 2~3 倍、d=5 快 7~8 倍）：

1. **运行期 key hash 索引**：`open()` 时给 47.8 万条 key 建 4 MB 开放寻址表（多花 17 ms
   启动时间）。原来每个终态都要在 60 万条 key 上二分 20 次随机访问，占掉模糊查询 60%
   以上的时间；换 O(1) 后单次只要一两次探测。
2. **零分配遍历候选块**：`CandTable::for_each` 直接回调指向 mmap 的 `(ptr, len)`，
   配合 `string_view` 做 map 键，省掉每条候选一次 `std::string` 构造。
3. **命中截断 + partial_sort**：d = 4/5 的命中可达 6 万条，按编辑距离升序先取前 6000 条；
   最终只输出 256 条，用 `partial_sort` 把排序从 O(N log N) 降成 O(N log K)。
4. **节点访问预算**：`FstReader::fuzzy_walk` 每个节点扣一次预算，`fuzzy()` 起步
   `kFuzzyNodeBudget = 300000`；极端串（32 个相同字母、键盘乱按）最坏 8.7 ms 内返回，
   不会在 DAWG 上无限展开。

### 逐键输入性能（ImeSession，39 段 × 5 轮 = 2615 次按键）

`tools/bench_session.cpp` 模拟真实逐键输入：每 `insert` 一个字母立即 `query`，
统计所有按键的延迟分布。修复前常规打字 p99 到 65.9 ms（单键最坏 98.7 ms：

`z` / `zh` 走 `FstReader::prefix` 扫全库几万个 key；正常整句被当拼错跑全库纠错；
候选不足 10 条就触发编辑距离 1~3 的模糊搜索）：

| 指标 | 修复前 | 修复后 |
|---|---|---|
| p50 | 2689.8 µs | 915.8 µs |
| p90 | 30234.3 µs | 5386.9 µs |
| p95 | 40779.0 µs | 6620.0 µs |
| p99 | 65933.5 µs | 8099.2 µs |
| max | 98702.8 µs（`z`） | 8991.6 µs（`wobuzhidaotazaixiangsh`） |

四处改动：

1. **前缀截断 + 高频热点索引**：`base.fst` 尾部内嵌 IPFX（见上），`z`/`zh`/`sh`/`ch`
   这类短前缀直接二分取候选（~50 µs）；索引未收录的前缀 DFS 截断到 4096 个 key。
2. **纠错与模糊按可信度分流**：`ime_query_unified` 整句已可信时不再跑
   `ime_query_correct`；`ime_query_phrase` 只要已经展开出多字词就只走浅层纠错
   （跳过邻音节 / 补字母重解码）；`FuzzyProgressive` 只在 `!sent_credible` 时触发，
   编辑距离按长度收紧（≤6 → 3，≤10 → 2，更长 → 1）。
3. **`SyllableIndex::IsSyllable` 改 O(1)**：原来线性扫 401 个音节还带 `strlen`，
   是 `DecodeInitials` / `DecodeSentence` 的主要开销。
4. **`FstReader::fuzzy` 节点预算**：见上一节第 4 条。

**2026-12-29 尾延迟再优化（P4 放宽 beam + 神经重排之后）**：P4 把整句 DP 放宽到
48/64/6、整句候选 16 条后，p99 上涨并非单次 DP 本身，而是「同一批变体反复整句解码」
把它放大了 10 倍以上：句尾单键纠错对最多 12 个末音节候选逐个重跑整串 `DecodeSentence`，
typo 纠错深搜再跑最多 32 次；同时采样显示 `DecodeSentence` 转移里约 95% 的时间花在
`PairContextOf` 对 `word_bigram.bin`（60 万条）的二分查找，而 DP 里绝大多数词对都
没有搭配记录（miss）。三处改动：

1. **句尾纠错批处理共享前缀 DP**（`DecodeSentenceTailVariants`）：前缀 `[0,S-1)`
   只解一次，各末音节变体只补进入末音节的边；与逐条解码结果逐位一致（65 组变体对拍 0 差异）。
   批处理探针用窄档 24/20/3/1.80，主整句仍用 P4 放宽档 48/64/6/2.50。全量 8476 用例
   评测指标逐项不变（全拼 66.50%/67.70%，MRR .721/.730）；3945 个整句输入里只有 5 例
   第 3 名之后的兜底候选有差异，top-1 全部相同。
2. **`word_bin` 加 1 MB Bloom 位图**（启动时用表内已有 hash48 置位，不命中的词对直接
   跳过 20 步二分；结果逐位不变）。单次 8 音节整句解码 2.46 ms → 1.10 ms。
3. **DP 裁剪后置**：同一位置原来每推入一个词就 `partial_sort` 一次，改为消费该位置前
   统一裁一次，保留集合不变。

实测（`bench_session` 39 段 × 5 轮 = 2615 次按键，同机；修改前后同口径）：

| 口径 | p50 | p90 | p95 | p99 | max |
|---|---:|---:|---:|---:|---:|
| 优化前（性能档、`taskset -c 2`） | 1167.2 µs | 4689.0 µs | 7340.2 µs | 12378.2 µs | 17538.9 µs |
| 优化后（性能档、`taskset -c 2`） | **786.2 µs** | **2278.8 µs** | **2656.4 µs** | **3677.8 µs** | **5018.6 µs** |
| 优化后关重排（性能档、绑核） | 519.3 µs | 1956.1 µs | 2292.4 µs | 2906.1 µs | 3884.0 µs |
| 优化前（power-saver、绑核） | 2092.3 µs | 8495.5 µs | 11920.4 µs | 23695.5 µs | 33415.3 µs |
| 优化后（power-saver、绑核） | **1443.8 µs** | **4261.0 µs** | **5041.4 µs** | **6618.1 µs** | **8781.7 µs** |

A/B 权衡（都基于优化后代码）：把**主整句** beam 也收窄到 24/20/3，p99 只再降
347 µs（3678→3331、-9%），但全拼 top-1 −1.71pp、top-5 −4.52pp，不采用；把神经重排
候选截到前 8 条 p99 无收益（噪声内，还会动排序），不采用。保留完整 beam 与 16 条
重排，把「成批重复解码」和「无效二分」这两个真正的放大项消掉才是质量无损的路径。

构建与运行（需要 onnxruntime 头文件与库，源文件为 `core/src/*.cpp` 全量）：

```bash
ORT_INC=platforms/android/app/src/main/cpp/onnxruntime/include
g++ -std=c++17 -O2 -Icore/include -I"$ORT_INC" tools/bench_session.cpp core/src/*.cpp \
    -o build/bench_session /usr/lib/x86_64-linux-gnu/libonnxruntime.so.1.32 -lpthread
./build/bench_session data 5
```

完整基准（延迟 / 启动 / 内存 / 体积 / 质量）与复现命令见 [BENCHMARK.md](BENCHMARK.md)。

### Android 外壳：声韵双拼两页键盘

Android 除 26 键和九宫格外的第三种布局（`LAYOUT_SY`）：第一页按 QWERTY 排布 23 个声母
（3 行 8+8+7，`zh`/`ch`/`sh` 替换 `e`/`u`/`i` 位），第 3 行末尾一个「空」键；点声母切到
第二页只列该声母可拼韵母，点「空」切到零声母韵母页（2 行 × 5 键：`a o e ai ao / ou an en ang er`），
选完把「声母+韵母」或「韵母」整串通过 `KeyboardLayout.Listener.onSyllable` 一次
`session.insert` 进会话，再自动回第一页连续组句。韵母页退格按上下文分派：缓冲里有拼音
就删拼音，缓冲空了才回第一页重选声母；两页总高对齐（232dp），切换时键盘不跳。对照表在
纯 Java 类 `SyllableLayout` 里，由 `data/keys.bin` 中至少有一个单字候选的 404 个音节反推
（没有单字候选的跨音节伪组合不会出现），`SyllableLayoutTest` 校验 404 总数与代表组合；
布局偏好存 `layout_mode`（0/1/2），兼容旧版 `t9_layout`。

### Android 外壳：查询放到后台串行线程

`session.query` 不再跑在主线程：`DapengImeService` 用一个 `HandlerThread`
串行执行候选查询，主线程只负责收键、更新 preedit 和显示。

- **快照查询**：`ImeSession.querySnapshot(pinyin, mode, max)` 走核心的
  `ime_session_query_state()`——只看 `(engine, pinyin, mode)`，不读写会话状态，
  后台线程查的时候主线程还能继续 `insert` / `backspace` / `reset`，不会互相等。
  查询只和引擎的 `learn` / `close` 共用一把锁（`ImeEngine` 监视器）。
- **新输入取消旧查询**：主线程每改一次状态就递增 `querySeq` 并
  `removeCallbacksAndMessages` 清掉队列里没开始的旧任务；后台任务开始前、
  写完结果后都核对代号，不是最新就丢弃；结果回到主线程还要再对一次代号，
  过期直接扔掉，只把最新输入的候选装回会话（`ime_session_set_candidates`）。
- **候选不闪空**：新输入后先保留上一批候选显示，等后台结果回来再替换；
  空格 / 点候选这类离散动作如果来得比后台快，`ensureCandidatesFresh()` 会在
  最新结果上等最多 150 ms，等不到再主线程同步兜底一次，保证不会提交错词。

## 权重覆盖规则

- 默认权重来自词库词频（已 log 压缩）。
- 用户词频经 `ime_learn()` 累加：`count >= 2` 时权重 = `100000 + log(1 + count)`，稳定置顶；
  `count == 1` 时只是 `10200 + log(2)`，相当于一个中频词，常见词仍能压过它。
  计数会随每次 Add 写进 WAL（原先只有新词才写，重开引擎次数会退回 1）。
- 模糊命中按 `1 / (1 + d²)` 衰减（d=1→1/2, d=2→1/5, d=5→1/26），
  平方衰减保证"打错一个键"稳赢"高频但差得远"的词。

## 用户配置（config.json）

用户偏好由 Flutter 设置页（`apps/settings`）写入，输入法在**激活**和**重新获得焦点**时读取，
所以改完设置切回编辑窗口就生效，不用重启进程或重切输入法。

| 平台 | 路径 |
|---|---|
| Windows | `%LOCALAPPDATA%\DapengIme\config.json` |
| macOS | `$HOME/Library/Application Support/dapengime/config.json` |
| Linux | `$XDG_DATA_HOME/dapengime/config.json`（回退 `~/.local/share/dapengime`） |

```json
{ "version": 1, "candidates_per_page": 9, "page_prev_keys": ["Minus"], "page_next_keys": ["Equal"] }
```

- `candidates_per_page`：每页候选数，3–9（受数字键 1-9 限制），默认 9。候选窗宽度、页码分母都跟着变。
- `page_prev_keys` / `page_next_keys`：翻页键的**中性键名**，不是虚拟键码——同一份配置能在
  Windows / Linux / macOS 通用，各平台接入层自己映射（Windows 见 `tsf_ime.cpp` 的 `VkOfKeyName()`）。
  默认 `-` / `=`，可选 `LeftBracket`/`RightBracket`、`Comma`/`Period`、`LeftArrow`/`RightArrow`。
- `PageUp` / `PageDown` 始终可用，不吃配置。
- 文件缺失、字段缺失、类型不对、JSON 损坏，一律回落默认值，不会让输入法起不来。

## 构建

> **词库数据不在 git 仓库里**：`data/` 下的运行时二进制、构建源料和 THUOCL 原始
> CSV 以 GitHub Release 附件分发（当前版本：[dicts-v0.1.25](https://github.com/huibiancheng/dapengime/releases/tag/dicts-v0.1.25)）。
> clone 仓库后先运行词库获取脚本下载并解压到 `data/`（三选一：
> `python tools/fetch_dict.py`、`tools\fetch_dict.bat`（Windows，免 Python）、
> `tools/fetch_dict.sh`（Linux/macOS，免 Python）），
> 测试、构建和各端打包脚本都依赖这些文件。仓库里只保留 `data/dicts.json`
> （词库清单与专业词库下载源）和 `data/manifest.json`（产物 sha256 明细）。

### 方式一：纯 Python，从原始词库完整重建（当前可用）

```bash
python -m pip install zhconv          # 仅构建期需要：把 rime-essay 的繁体词转简体
python tools/build_polyphone.py data            # 多音字表（依赖 large_pinyin.txt + pinyin_full.txt）
python tools/convert_lexicon.py data data/lexicon.txt
python tools/build_dict_v2.py data/lexicon.txt data/base.fst data/candidates.bin data/keys.bin
python tools/build_abbrev.py data/lexicon.txt data/abbrev.bin   # 简拼/混拼索引 v3（2~6 字）
python tools/extend_abbrev.py data/abbrev.bin data/lexicon.txt data/abbrev.bin  # 追加 7~10 字长词（v3）
# 或者在已有 ABB2/ABBR 索引上原地做格式迁移（保留原权重，无需 zhconv）：
python tools/convert_abbrev_v3.py data/abbrev.bin data/candidates.bin data/keys.bin data/abbrev.bin
python tools/build_initial.py data/lexicon.txt data/initial.bin # 首字母单字表（声母整句）
python tools/build_word_bigram.py --corpus <中文语料> --out data/word_bigram.bin --tri-out data/word_trigram.bin  # 词级搭配
python tools/build_emoji.py                                     # 表情索引（需 python3-emoji）
python tools/verify_format_v2.py data/base.fst data/candidates.bin data/keys.bin
```

> 数据文件格式统一为 v3；迁移老数据时，`build_dict_v2.py` 重建 `base.fst`/`keys.bin`/`candidates.bin`，
> `build_word_bigram.py` 重建两张词搭配表，`convert_abbrev_v3.py` 把旧 `abbrev.bin` 原地升到 ABB3。
> 引擎读端保留 v2/v1 兼容，混用旧文件也能打开，但 `abbrev.bin v3` 依赖同批 `keys.bin`/`candidates.bin`，必须成套替换。

`abbrev.bin` 必须和 `candidates.bin` 放在同一目录：引擎按候选表的路径推导出
`abbrev.bin`，文件缺失时简拼功能自动关闭，全拼照常可用。v3 的 `abbrev.bin` 内部
用 `ref` 回指 `keys.bin`/`candidates.bin`，三者必须同批生成（或一起用
`convert_abbrev_v3.py` 迁移），不能只换其中一个。

`initial.bin` 同样放在候选表同目录，只在声母整句里补"单字母 → 单字"这一跳；
缺失时声母整句自动降级为多字词路径，不影响全拼和简拼。

`word_bigram.bin`（词级 bigram）和 `word_trigram.bin`（三元组，只给 n-best 重排用）
放在候选表同目录。**2026-12-29 起语料只保留可商用许可**：删掉了 THUCNews（学术
免费、商用需授权）、MoeGirlPedia（CC BY-NC-SA 3.0）、COIG-CQIA（许可未写明）、
webText2019zh（研究语料授权不明）和 MagicData（仅非商业）；补入 BAAI 新闻、
ChineseWebText2.0-HighQuality、Chinese-C4、二十六史、知乎 shard 2，把维基扩到
1.5 亿字，并进一步补齐口语与网络用语：LCCC large（微博口语对话）、百度贴吧
「孙笑川吧」「弱智吧」、BAAI IndustryCorpus2 的游戏/影视娱乐/文学情感/体育/
餐饮住宿/旅游六个行业子库。当前 20 个语料文件合计 **19.404 亿汉字**，逐文件用量
与复现命令见 `~/dev/corpus/CORPUS_INDEX.md`。各来源许可：

| 语料 | 用量（汉字） | 许可 | 来源 |
|---|---:|---|---|
| corpus_spoken（LCCC base + large + AISHELL-1） | 5.5750 亿 | MIT / Apache-2.0 | [silver/lccc](https://hf-mirror.com/datasets/silver/lccc)、[AISHELL-1](https://hf-mirror.com/datasets/AISHELL/AISHELL-1) |
| corpus_tieba（贴吧孙笑川吧/弱智吧） | 1.2346 亿 | ODC-BY | [KrisTHL181/tieba-sunxiaochuan-ruozhi](https://hf-mirror.com/datasets/KrisTHL181/tieba-sunxiaochuan-ruozhi) |
| corpus_industry2_game / film / lit / sports / hotel / tourism | 0.3723 / 0.5095 / 0.5075 / 0.3836 / 0.3837 / 0.3824 亿 | Apache-2.0 | [BAAI/IndustryCorpus2](https://hf-mirror.com/datasets/BAAI/IndustryCorpus2) 行业子库 |
| corpus_novel（webnovel-chinese 分片 0） | 0.8000 亿 | Apache-2.0 | [wdndev/webnovel-chinese](https://hf-mirror.com/datasets/wdndev/webnovel-chinese) |
| corpus_wiki（维基 20250901 快照） | 1.5001 亿 | CC BY-SA 4.0 / GFDL | [wtlaser126com/wikipedia-zh-cn](https://hf-mirror.com/datasets/wtlaser126com/wikipedia-zh-cn) |
| corpus_zhihu2026 / _2（知乎问答 shard 1、2） | 0.8971 + 0.7395 亿 | ODC-BY | [KrisTHL181/zhihu-qa](https://hf-mirror.com/datasets/KrisTHL181/zhihu-qa) |
| corpus_fineweb2（cmn_Hani） | 2.3380 亿 | ODC-BY | [HuggingFaceFW/fineweb-2](https://hf-mirror.com/datasets/HuggingFaceFW/fineweb-2) |
| corpus_edu_cci2（chinese-fineweb-edu） | 0.8411 亿 | Apache-2.0 | [opencsg/chinese-fineweb-edu](https://hf-mirror.com/datasets/opencsg/chinese-fineweb-edu) |
| corpus_medical（Chinese-Medical-Instruct-1M） | 0.3346 亿 | CC BY-SA 4.0 | [Mxode/Chinese-Medical-Instruct-1M](https://hf-mirror.com/datasets/Mxode/Chinese-Medical-Instruct-1M) |
| corpus_taptap（手游评论） | 0.0245 亿 | CC BY 4.0 | [everyinfra/taptap-...](https://hf-mirror.com/datasets/everyinfra/taptap-chinese-mobile-game-reviews) |
| corpus_news_cn（IndustryCorpus_news zh） | 0.6614 亿 | Apache-2.0 | [BAAI/IndustryCorpus_news](https://hf-mirror.com/datasets/BAAI/IndustryCorpus_news) |
| corpus_webtext2_hq（ChineseWebText2.0-HighQuality） | 0.8164 亿 | Apache-2.0 | [Morton-Li/ChineseWebText2.0-HighQuality](https://hf-mirror.com/datasets/Morton-Li/ChineseWebText2.0-HighQuality) |
| corpus_c4（chinese-c4） | 0.8174 亿 | CC-BY-4.0 | [shjwudp/chinese-c4](https://hf-mirror.com/datasets/shjwudp/chinese-c4) |
| corpus_histories（二十六史） | 0.2852 亿 | CC-BY-4.0 | [JinyangWang27/chinese-official-histories](https://hf-mirror.com/datasets/JinyangWang27/chinese-official-histories) |

产物只保留词对/三元组的 48 位 hash 与量化分数，不再分发原文；CC-BY / ODC-BY /
CC-BY-SA 来源对外发布时须保留署名与相同方式共享条款。
> 注：`data/word_bigram.bin`、`word_trigram.bin`、`word_unigram.bin` 已用上述 19.404 亿
> 可商用语料按体积上限（60 万对 / 30 万三元组 / unigram≥2 次）重跑；Release 里的
> `dicts-v0.1.25` 附件仍是旧版，待重新发布后同步。

口语语料用 `tools/prep_corpus_text.py` 去分词空格、拼音和 `[LAUGHTER]` 类标签；
新闻/小说/维基/网页/知乎用 `tools/fetch_corpus.py` 或 `tools/fetch_hf_corpus.py`
从 hf-mirror 流式下载，边读边抽 `text` 字段、按汉字数截断，不把几 GB 原文件整份落盘：

```bash
# 口语语料（LCCC base + large 5.57 亿 + AISHELL-1 转写 0.02 亿；不再包含 MagicData）
python3 tools/prep_corpus_text.py --lccc lccc_base_train.jsonl.gz lccc_large.jsonl.gz \
    --aishell1 aishell1_transcript.txt --out corpus_spoken.txt
# 贴吧语料（孙笑川吧/弱智吧，ODC-BY；原始分片见 tools/prep_tieba_corpus.py 说明）
.venv-corpus/bin/python tools/prep_tieba_corpus.py --raw tieba/ --out corpus_tieba.txt

# 小说 / 维基 / 新闻 / 高质量网页 / 中文 C4 / 史书 / 知乎（每个按目标字数截断）
python3 tools/fetch_corpus.py --preset novel --max-chars 80000000 --out corpus_novel.txt
python3 tools/fetch_corpus.py --url wikipedia-zh-cn-20250901.json --field text \
    --max-chars 150000000 --out corpus_wiki.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset baai_news --max-chars 80000000 --out corpus_news_cn.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset webtext2_hq --shards 0,1 --max-chars 100000000 --out corpus_webtext2_hq.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset chinese_c4 --shards 0 --max-chars 100000000 --out corpus_c4.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset histories --max-chars 100000000 --out corpus_histories.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset zhihu --shards 1 --max-chars 120000000 --out corpus_zhihu2026.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset zhihu --shards 2 --max-chars 90000000 --out corpus_zhihu2026_2.txt
# IndustryCorpus2 六个行业子库（游戏/影视娱乐/文学情感/体育/餐饮住宿/旅游，Apache-2.0）
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset industry2_game --max-chars 45000000 --out corpus_industry2_game.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset industry2_film --max-chars 60000000 --out corpus_industry2_film.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset industry2_lit --max-chars 60000000 --out corpus_industry2_lit.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset industry2_sports --max-chars 45000000 --out corpus_industry2_sports.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset industry2_hotel --max-chars 45000000 --out corpus_industry2_hotel.txt
.venv-corpus/bin/python tools/fetch_hf_corpus.py --preset industry2_tourism --max-chars 45000000 --out corpus_industry2_tourism.txt

# 编译 C++ 加速构建器并统计（20 个语料文件合计 19.404 亿字）
mkdir -p build && g++ -O3 -std=c++20 -o build/ngram_builder tools/ngram_builder.cpp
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

口径：bigram 用 PMI（`log10(c_ab·N/(c_a·c_b))`）再按共现次数收缩（`shift=10`），只留
正搭配；trigram 用条件 PMI（`log10(c_abc·c_b/(c_ab·c_bc))`）。19.404 亿字分词后
11.217 亿 token / 39.6 万种词，第二遍统计出 8973 万种词对、2.885 亿种三元组；正搭配
词对 537.7 万条，按共现次数保留前 **60 万条**（4.8 MB）；正条件搭配三元组 2000.4 万条，
保留前 **30 万条**（2.4 MB）。同一遍分词还输出 `word_unigram.bin`（36.2 万词，score =
log10 出现次数，过滤 count=1）；运行时按 20% 折入词典词频——语料单字因分词口径比词典
高约 1 个 log10，直接替换会打乱按词典标定的单字惩罚与句尾纠错，折中后回归全过。

实测 19.404 亿字全量重跑 16 分 51 秒（`ngram_builder` 把 11 亿 token 序列落盘临时文件
再流式读回，避免与词对/三元组哈希表叠加 OOM）。
想换覆盖率/体积可调 `--max-pairs` / `--max-triples`
（例如 120 万对 + 80 万三元组约 16 MB，留出集 bigram 60.1% / trigram 21.7%）。

`tools/ngram_builder.cpp` 是 C++ 加速版，统计口径与 Python 参考实现
`tools/build_word_bigram.py` 一致；在 2703 万字子集上两份实现产出的
`word_bigram.bin` / `word_trigram.bin` SHA-256 完全相同（unigram 表同口径）。`--corpus` 也可以指向任意
UTF-8 纯文本（`--format text`，一行一段）或 JSONL。整个统计只在构建期进行，运行时
完全离线；文件缺失时自动跳过这一层，不影响全拼/简拼。

留出集评估（`tools/eval_ngram.py`，LCCC valid 60.5 万字 / 35.8 万 token，不参与训练）：

| 指标 | 旧版（6000 万字） | 当前（19.404 亿字，60万/30万条） |
|---|---:|---:|
| bigram 整体命中 | 39.37% | **53.09%** |
| bigram 出现 ≥2 次的词对 | 78.54% | **85.81%** |
| trigram 整体命中 | 9.02% | **14.57%** |
| trigram 出现 ≥2 次的三元组 | 62.46% | **75.03%** |

```bash
python3 tools/eval_ngram.py --corpus lccc_valid.txt \
    --bigram data/word_bigram.bin --trigram data/word_trigram.bin
```

`emoji.bin` 同理放在候选表同目录，缺失时只是没有表情检索，不影响文字输入。

`zhconv` 只在构建词库时用到，运行时不依赖 Python。rime-essay 是繁体词频表，
不转换的话「因为/现在/已经/他们」这类高频虚词拿不到真实词频，会被同音生僻词
（淫威、易经）压到候选后面。

实测：91.7 万词条 / 61.6 万拼音键，`build_dict_v2.py` 约 13 秒 / 1.3 GB 内存，`verify_format_v2.py` 三种查询全通过。

### 方式二：C++ 核心引擎（MinGW 已验证）

本机已用 WinLibs MinGW-w64（GCC 16.2.0）编译通过。`build.bat` 也可在 PATH 有 `g++` 时直接使用。

```bash
# C++ 构建器写 v3（base.fst/keys.bin/candidates.bin），与 Python 版格式一致；abbrev.bin 需另跑 Python 工具
build/build_dict.exe data/lexicon.txt data/base.fst data/keys.bin data/candidates.bin
build/test_core.exe  data/base.fst data/keys.bin data/candidates.bin
```

### 英文词库（eng.bin，可选）

英文候选是可选功能：core 自动发现 `candidates.bin` 同目录下的 `eng.bin`
（启动时加载；运行中新增/删除/改动文件，下一次按键热重载，不用重启）。
缺文件时英文输入没有候选，其他一切照旧。

```bash
# 数据源：npm 包 subtlex-word-frequencies（SUBTLEX-US 字幕词频，7.4 万词），放到 data/subtlex-index.json
# 取词频前 3 万 + 合并 tools/eng_curated.txt（人工精选互联网/科技词约 130 条），
# 去重、按字母序写 eng.bin（约 400KB，30119 词）
g++ -std=c++17 -O2 -o build/build_eng.exe tools/build_eng.cpp
build/build_eng.exe            # 仓库根目录运行，产出 data/eng.bin
```

分发：Android 设置页从 Release（tag `dicts-eng-1`）下载，带大小 + SHA-256 校验；
Windows/macOS/Linux 用户把 `eng.bin` 手动放进 `candidates.bin` 同目录。
重建词库后要同步更新三处：`data/dicts.json`（english 条目）、`EngDict.java`
（`EXPECT_SIZE`/`EXPECT_SHA256`）、Release 附件。

### 回归测试

`test/` 下是全部测试。主力是 `test_regress.cpp`——把真实使用中踩过的坑逐条固化成
断言（单引号切分、拼错纠正、候选层次、排序规则、学词校验、老词库过滤、整句组句、
声母整句、累积成词、候选脏数据闸门、混拼用户词门槛、接口参数契约、数据文件 v3 头校验，共 437 条）。
`run_tests.bat` / `run_tests.sh` 编译到 `build/` 后把下面各项依次跑完，收集齐全部
失败再退出（退出码 0 = 全过）：

| 步骤 | 内容 |
| --- | --- |
| `test_regress` | 上述 437 条回归断言 |
| `test_config` / `test_user_trie` / `test_learn` | 配置自检、用户词库快照/WAL、学词链路（均带断言） |
| `test_core` | 交互工具；runner 里以空输入做引擎冒烟（崩溃即失败） |
| `test_english` | 英文词库：加载/前缀/词频序/pinyin_len/权重/损坏文件/热重载（合成 fixture）+ 真实 `data/eng.bin` 端到端 |
| `tools/verify_manifest.py` | `data/` 与 `manifest.json` 逐文件核对 size + sha256，确保「测的就是要发的」 |
| `tools/check_builders.py` | Python/C++ 双构建器输出逐字节比对；内置词库覆盖 .5 舍入边界与 float32 精度用例，`--real data/lexicon.txt` 可对真实词库加测 |

```bash
test/run_tests.bat          # Windows：编译并跑上面全部
test/run_tests.sh           # Linux / macOS（含 Android 侧 Java 用例）
test/run_android_tests.sh   # 只跑 Android 侧纯 Java 逻辑；BackspacePlannerTest、
                            # SyllableLayoutTest 只需 JDK；VoicePackTest 另需 android.jar
```

GitHub Actions（`.github/workflows/ci.yml`）在 push / PR 时自动跑：Windows runner 装
MinGW、从 Release 拉取词库附件后执行 `run_tests.bat` 全套；Ubuntu runner 编译运行
Android 侧三个 Java 用例。

Android 侧的按键行为放在 `BackspacePlanner`（纯 Java，不引用 Android 类型）里决策，
由 `test/android/BackspacePlannerTest.java` 守住——比如「整串拼音选完、中文已上屏
后再按回退键，必须只是删一个字，不能把中文变回拼音」；`SyllableLayoutTest.java`
守住声韵双拼的 23 声母 + 10 零声母韵母、394 个声母韵母音节与 ü 映射。

失败会打印该条的实际候选列表（`词(消耗拼音数)`）并以退出码 1 结束，适合挂到提交前。
用户词库写到临时目录（Windows `%TEMP%\dapeng_test_regress`），不碰真实词库。

用例都来自具体反馈，比如「打 `lajixiang` 只出单字、漏掉『垃圾』」这条：

```
FAIL phrase lajixiang 含 垃圾  (垃圾箱(9) 垃圾相(9) 啦(2) 拉(2) 喇(2) …)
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
- `base.fst` / `keys.bin` / `candidates.bin` / `abbrev.bin` / `initial.bin` / `bigram_seed.bin` / `word_bigram.bin` / `word_trigram.bin` / `word_unigram.bin` — v3 词典（10 个运行时文件共 50.5 MB），必须与 DLL 放同一目录
- `install.bat` / `uninstall.bat` — 命令行快捷方式

把整个 `release/` 目录交给用户，双击 `ime_setup.exe` 安装，出现「设置 → 应用」里的卸载项；再次运行选「卸载」即可干净移除（注销 TSF 各类别、删文件、删注册表、清 HKCU 缓存）。`/dryrun` 参数只打印不改动。

发布给用户的压缩包：

```bash
# Windows：build_ts.bat 之后运行，产物 dist\dapeng-ime-windows-<VERSION>.zip
platforms\windows\pack_release.bat

# Linux/macOS：同时产出 zip（通用，约 23 MB）和 tar.xz（LZMA2 最高压缩，约 18 MB）
packaging/windows/make-release-archive.sh
```

> v3 词典本身已经把 77 MB 压到 42.3 MB；再套一层 `tar.xz -9e` 约 18 MB、zip -9 约 23.5 MB。Android APK 里 assets 默认走 deflate 压缩（只对 `onnx`/`txt` 关了压缩），APK 随词典缩小同步变小；Android 的 `ASSET_VERSION` 已升到 `.v6`，覆盖安装后会重新解压新格式。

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
| 开源词库下载 + 转换（91.7 万词条 / 61.6 万键） | ✅ 完成 |
| FST v3 / DAWG 压缩（结构压缩 75.9%，全套体积 -45%） | ✅ 已实现并通过 Python 验证与回归 |
| 精确 / 前缀 / 模糊查询 | ✅ 全部验证通过 |
| 简拼索引（`abbrev.bin`，18.1 万键） | ✅ 已实现，缺文件自动降级为全拼 |
| 混拼（`fenghl`→风火轮） | ✅ 折简拼键 + 拼音校验，7~33 µs |
| 多音字全读音（523 字） | ✅ `tan`→弹、`hang`→行、`chong`→重 实测通过 |
| 整句组句（字母级 DAG + Viterbi + n-best 重排） | ✅ 原先 21 句中 18 句正确（86%）；加 bigram/trigram 重排后公开列出的 3 个错例（现在几点了 / 明天见 / 这是我的责任）均首位正确 |
| 声母整句（`wsm`→为什么） | ✅ 首字母词格 + beam，支持混打；词级 bigram 自举（`zgrm`→中国人民） |
| 全角标点转换 | ✅ 可配置开关，默认开启 |
| 磁盘二进制格式 v3 + mmap（兼容旧 v2/v1 读入） | ✅ 格式验证通过，437 条回归全过 |
| 用户词频覆盖 + 排序 | ✅ 已实现 |
| C++ 核心引擎编译 | ✅ MinGW 编译通过，与 Python 构建器字节级一致 |
| Windows TSF 外壳 | ✅ 已实现，COM 冒烟测试通过 |
| Linux IBus 引擎 | ✅ 已实现，GTK3 实测中文上屏 / 数字选词 / 零延迟整词 |
| macOS IMK 外壳 | 🚧 源码与构建脚本已提供，待 macOS 真机编译验证 |
| iOS 键盘扩展 | 🚧 源码与 XcodeGen 工程已提供，待 iOS 真机编译验证 |
| Windows 托盘菜单 | ✅ 独立进程 + 图标常驻可见区 + 开机自启 |
| Windows 一键安装/卸载 exe | ✅ 已实现，UAC 提权 + 卸载项 + 干净卸载，回归测试通过（系统注册需用户实测） |
| 用户配置（候选数 / 翻页键 / 全角标点 / 配置路径） | ✅ C++ 解析完成（23 项自检通过），Windows 侧已生效 |
| Flutter 设置页（五平台工程） | ✅ Windows 已构建出包，随安装程序一起部署 |
| 安卓设置页（Flutter 嵌入） | ✅ 出包机构建验证通过：Flutter 3.50 AAR（release）+ AGP 8.11.1 / Gradle 8.13 / compileSdk 36 出 release APK（versionCode 48，含 Flutter 引擎与全部词典 assets）；修复了 EngDict fetchOnce 缺 File 参数、SettingsActivity EventSink 未限定、AAR 坐标 `:1` 应为 `:1.0` 三处编译错误。真机验证通过：红米 2410DPN6CC 上安装（测试 keystore 签名）→ SettingsActivity（Flutter 嵌入页）正常启动、libflutter.so 加载、Impeller 渲染引擎初始化、无 FATAL 崩溃；IME 服务 `DapengImeService` 可注册、启用并设为默认。设置页 UI 的视觉效果与打字手感需人工上手确认 |
| 英文候选（可选词库 `eng.bin`） | ✅ 已实现：core 热加载 + Android 设置页按需下载（Release `dicts-eng-1` 已发布），test_english 89 条断言通过（含中英混输）；Windows/macOS/Linux 手动放置 |

## 后续平台接入

| 平台 | 入口 | 接核心的方式 |
|---|---|---|
| Windows | TSF in-proc COM DLL | C ABI 直接链接 |
| Linux | IBus engine | C ABI 静态链接 |
| Android | InputMethodService | JNI 加载 .so |
| macOS | InputMethodKit 输入法 | C ABI 静态链接（源码已提供，待编译验证） |
| iOS | 键盘扩展 + App Group | ObjC++ 桥接 C ABI（源码已提供，待编译验证） |

配置层已经跨平台：`core/src/ime_config.cpp` 负责路径与解析，Flutter 设置页一套代码覆盖五端，
各平台接入层只要把 `ImeConfig` 读出来，管住候选窗的页大小和翻页键即可。

## 许可证

项目代码采用**双重授权**：开源默认 [GPL-3.0](LICENSES/GPL-3.0.txt)（个人与开源
项目免费），企业要在不开源的前提下闭源集成/分发须购买[商业授权](LICENSES/COMMERCIAL.md)，
详见 [LICENSE](LICENSE)。

内置词典与表情数据来自 README 中列出的上游数据源，各自遵循其原始许可证；
分发时请一并保留对应来源与许可声明。

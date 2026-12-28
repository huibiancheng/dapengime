# dapengime 候选词精度优化计划

目标：在离线、无云端的前提下，把拼音输入的候选排序精度继续往上推。
原则：**先可度量，再改一处，验一处**。每步都必须有留出集指标和回归测试，不靠体感和个例。

当前基线（2026-12-28）：

| 指标 | 现状 |
|---|---|
| 词典 | 95.02 万词条 / 64.39 万拼音键（补词库后），9 个运行时文件 55.9 MB |
| 语料 | 旧 4.83 亿字 + 新 5.49 亿字 = 10.37 亿汉字（`~/dev/corpus/text/corpus_*.txt`） |
| 整句 top-1 | aishell 800 例：PMI 74.1% → 8M 字级 LM 空上文 90.9% → 带上文 93.3%（可命中子集口径） |
| ngram | 10.37 亿字重统：bigram 120 万条 / trigram 80 万条 / unigram 33.6 万词；留出覆盖 57.27% / 17.98% |
| 评测基线 | P0 已建：`eval/` 997 句 × 4 模式（带/不带上下文）+ 500 词；P4 后全拼 top-1 64.69%（无上下文）/ 65.60%（有上下文），指标见 `docs/EVAL_BASELINE.md` |

依赖关系：

```
P0 评测基线 ──┬─> P1 词库补齐 ──> P2 ngram 重建 ──> P3 读音模型
              ├─> P4 整句解码 / n-best / 重排
              └─> P5 排序标定与个性化
                          └────> P6 收官回归、清单、发布
```

---

## P0 评测基线（所有后续改动的前提）

**要做的事**

1. 建 `tools/gen_eval_set.py`：从留出语料（新语料尾部未参与统计的部分 + aishell）抽 800–1500 句，自动生成四种输入：全拼、简拼（首字母）、混拼（前全后简）、1 处邻键错。每句附上"上一句"作为上下文。
2. 建 `tools/eval_ime.py`，调用 `tools/dict_query`（或新写一个批量查询可执行文件，走 `ime_query_unified`），输出：
   - 整句 top-1 / top-5 命中率，MRR；
   - 候选列表 top-1 / top-9 覆盖（针对 2–4 字单词查询）；
   - 平均选词次数（模拟"按空格选整句"的最小按键数）；
   - 按输入长度、全拼/简拼/混拼/含错分桶。
3. 建误差归因：对每个 top-1 错误判定 A/B/C/D 四类：
   - A. gold 不在 n-best（召回瓶颈）
   - B. gold 在 n-best 但没排第一（判别瓶颈）
   - C. 被 `whole_word`/简拼短路，未进重排（覆盖缺口）
   - D. 词典里没有正确词/读音（词表+读音瓶颈）
4. 把指标写进 `docs/EVAL_BASELINE.md`，每次改动前后对照。

**验收**：同一评测集两次运行结果一致；改任何一个排序参数都能看到分项指标变化。

**这一步先行的理由**：词库、ngram、重排三项都会改 top-1，没有统一评测就无法判断哪项真有效、哪项只是把错误挪了位置。

**本轮实测（2026-12-28，结果全文见 `docs/EVAL_BASELINE.md`）**

- 评测集：LCCC valid 留出集 997 句（3–10 字，固定种子 20261228）× 4 模式（全拼/简拼/混拼/1 处邻键错）× 带/不带上一句上下文；词级 500 个 2–4 字高频词。共 8,476 条查询，120 秒跑完（含神经重排）。
- 全拼 top-1 63.29%（无上下文）/ 64.09%（有上下文），top-5 73.2%，nbest 召回 76.6%；≥6 字句 top-1 掉到 50%–62%。
- 简拼 top-1 6.0%、混拼 9.3%、邻键错 7.8%：A 召回占 73%–94%，是最大短板（简拼 nbest 召回仅 10.1%）。
- 词级 exact top-1 94.2%、top-9 100%（500 个高频词，492 个二字、8 个三字）。
- 归因（无上下文/有上下文）：全拼 A 219、B 120/114、C 23/21、D 4；简拼 A 734、C 182；混拼 A 846；邻键错 A 869。
- 评测器用真实 `ime_query_unified` + 8M 神经重排（编译时定义 DAPENGIME_HAVE_RERANK 并链接 onnxruntime），上下文通过 `ime_learn("", 上一句)` 灌进 `recent_words`。
- 工具：`tools/gen_eval_set.py`、`tools/eval_ime.py`、`tools/eval_ime.cpp`；评测集落在 `eval/`。
- 发现的测试毒化：`~/.local/share/dapengime/pro/enabled.txt` 曾只剩 `english` 一项，会让本机所有 pro 词库停用；评测时已用独立空 `XDG_DATA_HOME` 隔离。

---

## P1 词库补齐（本轮先做）

**问题**：新语料里大量 2019 年后的词和游戏/直播词不在词典里；已有词权重来自不同年代来源，量纲不齐（短视频 69 分，而语料词频折算约 354 分）。

**子步骤**

1. **修构建链 bug**（立即做）
   - `convert_lexicon.py` 读 THUOCL 找 `data/thuocl/*.csv`，实际文件在 `data/*.csv` → 找不到就静默 0 条，重建会丢 15.5 万词。改成两个路径都扫，缺目录时报错。
   - `data/diming.csv` 首行 UTF-8 BOM → `build_pro_dicts.py` 用 `utf-8` 读、词条带 `\ufeff` 落盘。改成 `utf-8-sig` + 清洗。
   - `build_pro_dicts.py` 不写 `word_count`/`description` → `dicts.json` 里 diming `word_count: 0`。改为按实际条数回写。
   - `data/car.csv` 缺失（THUOCL-pinyin 有 1752 条）→ 从 jsdelivr 拉回 `output/car.csv`。
2. **新语料 OOV 新词挖掘**
   - 工具 `tools/mine_lexicon.cpp`：在 10.37 亿字上平衡抽样统计 2–3 字 CJK ngram 频次，过滤掉已在词典里的词，按凝固度（各切分点最小 PMI）+ 左右边界熵 + 全语料复核频次筛候选。
   - 全语料复核候选频次，转成分级权重 `weight = log10(count+1)×100`（与 THUOCL 同尺度）。候选表落 `build/lexicon_candidates.tsv`（`data/` 被 git 忽略，且候选精度约 3%，不当交付物入库）。
   - **实测结论**：纯统计挖掘在通用语料上只出「治疗方 / 个小时 / 了一下」类跨词碎片，真新词极少，因此只当词根池；入典词改由人工从候选 + 业务场景整理。**已有词提权**清单未在本轮产出，归入 P5 词频标定统一做。
3. **领域词表**
   - 游戏（梦幻西游门派/装备/召唤兽/五开术语）+ 直播运营（口播/投流/完播率等），人工整理进 `data/lexicon_domain.txt`，拼音逐个核对。
   - 现代人名/公司名/作品名不手写，本轮从探针词表人工筛出通用新词写进 `data/lexicon_extra.txt`；更大规模的实体抽取留待 P2/P4 的语料侧处理。
4. **合入与重建**
   - `data/lexicon_extra.txt`（新词）+ `data/lexicon_domain.txt`（领域词）作为声明式来源，`convert_lexicon.py` 末尾合并（同键取大权重，冲突打印报告）。
   - 重建顺序：`convert_lexicon` → `build_dict_v2` → `build_abbrev`（2–6 字）→ `extend_abbrev`（7–10 字）→ `build_initial` → `build_bigram` → `verify_format_v2` → 回归测试。
   - 更新 `manifest.json` 的 size/sha256 并跑 `verify_manifest.py`。
   - 注意：`build_abbrev.py` / `extend_abbrev.py` 读 `essay.txt` 真实词频需要 `zhconv`，必须用带 zhconv 的解释器（本机 `.venv-corpus/bin/python`），否则简拼/混拼排序会退化并触发回归失败。

**验收**
- 现代通用探针 608 个：旧词库缺 187 → 新词库缺 15（剩余为含字母/数字的词，纯拼音词库本就不收）。
- 游戏/直播探针 297 个：旧词库缺 123 → 新词库缺 2（剩余：红书、道具有偿；红书见下方风险，道具有偿为生僻短语）。
- `test_regress` 全过；`manifest` 校验通过。

**风险**：自动挖掘会带入"这是/的话"类碎片或错误词。规则：只自动收录高置信候选，灰区只进 `build/lexicon_candidates.tsv` 不直接进词典；所有新增词在提交说明里按来源列出。
**已发生的坑**：候选频次按子串计数会虚高——「红书」4618 次里有 4499 次其实来自「小红书」，权重被算到 366，导致 `hongshu` 把「红薯」顶到第二。已从 `lexicon_domain.txt` 删除。后续任何人工加词都要先看它是不是更长高频词的子串。

---

## P2 用 10.37 亿字重跑 ngram + 覆盖率扩展

1. `ngram_builder` 参数从 60 万对 / 40 万三元组扩到 **120 万对 / 80 万三元组**（约 16 MB），三元组词表从 top 3 万扩到 10 万，`--tri-min-count` 降到 4。
2. 用新词表重跑全部 12 个 `corpus_*.txt`，内存约 9 GB（swap 兜底），先跑子集确认口径。
3. 留出集复评：bigram 54.7% → 目标 65%+，trigram 17.8% → 目标 30%+。
4. 如 bigram 仍偏口语，按域分层统计（新闻/社区/游戏）单独出表，避免专业词被通用高频压掉。

**验收**：留出覆盖率、`eval_ngram.py`、整句 top-1 三项同时提升；否则回退参数。

**本轮实测（2026-12-28，参数按上面执行）**

- 命令：`build/ngram_builder --corpus ~/dev/corpus/text/corpus_*.txt --max-chars 1100000000 --vocab-top 150000 --min-count 12 --max-pairs 1200000 --tri-top 100000 --tri-min-count 4 --max-triples 800000`；13 分 04 秒，峰值内存 8.4 GB，swap 0，全量 1,037,268,218 汉字 / 595,006,435 token / 335,922 种词。
- 产物：`word_bigram.bin` 1,200,000 条 9.6 MB（原 60 万 / 4.8 MB）；`word_trigram.bin` 800,000 条 6.4 MB（原 40 万 / 3.2 MB）；`word_unigram.bin` 335,922 词 2.69 MB（原 286k / 2.29 MB）。正搭配词对 330.7 万、三元组 1019 万（都远大于保留条数）。
- 留出集（LCCC valid，60.5 万汉字）复评：
  - bigram 54.73% → **57.27%**（+2.54pp）；≥2 次 85.75% → 86.84%；≥5 次 91.62% → 92.36%。
  - trigram 17.77% → **17.98%**（+0.21pp，基本没动，未达 30% 目标）。
- 结论：bigram 方向对但 120 万条只换来 2.5pp；trigram 加倍条数几乎无效，原因不是语料量而是**选表按条件 PMI×收缩排序，优先留下跨领域低频怪搭配**，LCCC 口语里真正常见的三元组反而没进前 80 万（新加的 40 万条只命中 398 个留出三元组）。下一轮应换选表准则（如 count 加权 / 要求跨语料域出现 / 按域分层各出表）再扩条数，堆 `--max-triples` 没用。
- 回归：`run_tests.sh` 全步骤通过（regress 429/0、english 102/0、pro 54/0），manifest 9/9 一致。

---

## P3 读音级模型（多音字、姓氏、地名）

1. 从 `large_pinyin.txt` / 词表词频反推每个字的 **读音级词频** `P(字, 读音)`，替换 `build_polyphone.py` 现在的"出现次数占比 + 0.45 打折"启发式。
2. 姓氏/地名特殊读音表（曾 zeng、仇 qiu、单 shan、解 xie、区 ou、查 zha、尉迟、长孙、六安、蚌埠、丽水…）。
3. 儿化、轻声单独处理；单字权重与词频统一量纲。

**验收**：`ji` 的首位不再是"给"；`tan/dan`、`hang/xing`、`chong/zhong` 回归不退化；姓氏评测集（100 个常见姓名拼音）top-1 提升。

---

## P4 整句解码、n-best 与重排

1. **先量 oracle 召回**：用 P0 的 A 类错误占比，判断瓶颈在召回还是判别。
2. 若召回不足：扩大 k-best（每位置多前驱、放宽 1.8 分差、A*/Eppstein 精确 k-best），整句候选从 4 条扩到 8–16 条。
3. 补覆盖：
   - `whole_word` 短路时，对"整词 vs 最佳整句"做一次二选一重排；
   - 简拼/混拼候选层纳入重排（`abbrev.bin` 路径）。
4. 重训 LM：用新语料（FineWeb-2、知乎、教育、二次元、医疗）+ 游戏/直播文本微调 8M 模型；上下文 8 词 → 128–192 字；int8 量化换延迟。
5. 置信门 `kRerankConfidence=0.30` 改为 dev 集校准（margin → 正确率曲线），权重 `0.45/0.60` 网格搜索。

**验收**：aishell 800 例 top-1 93.3% → 95%+；oracle 召回 97%+；延迟 p95 不显著变差。

---

## P5 排序标定、上下文与个性化

1. **词频标定**：词典旧权重与新语料 unigram 做 log 频率回归，高置信区用 unigram、低频回退；取消 20/80 这种拍脑袋折中。
2. **学习排序**：把 `10000/100000/10200` 层间常数和人工权重换成特征模型（log 词频、用户词、最近使用、bigram/trigram、LM 分、拼音匹配度、字数、来源层），评测集 + 本地选择记录训练。
3. **负反馈**：上屏后立刻退格/重选，降低该候选权重。
4. **场景感知**：读前台应用名（纯本地），玩梦幻西游时加载游戏词表 + 游戏 bigram，写代码时切 IT 词表；专业词库从"只有词表"升级为"域语言模型"。
5. **个人语言模型**：最近 500–2000 字 cache LM；允许指定本地目录（直播脚本/口播稿/文案）构建个人 bigram/trigram。

**验收**：个性化开启前后 user 相关查询 top-1 提升；无网络、无上传。

---

## P6 收官

- 全量回归（`test/run_tests.sh`）、manifest、Release 清单、README 数字同步。
- 评测报告归档 `docs/EVAL_REPORT.md`，记录每项改动的收益和代价。

---

## 本轮执行记录（2026-12-28，P1 补词库）

- [x] P0 计划与基线定义（本文档）
- [x] P1.1 修构建链 bug
  - `convert_lexicon.py`：THUOCL CSV 找 `data/thuocl/*.csv` 改为回退 `data/*.csv`，找不到直接报错；排除 `car.csv`（只喂专业词库，避免 14.8 万词被误提权）。
  - `build_pro_dicts.py`：`utf-8-sig` 去 BOM；按实际条数回写 `word_count` / description（diming 0 → 44802）。
  - 下载 `data/car.csv`（THUOCL-pinyin 1752 条）；重建 11 份 `pro_*.txt` 并写回两份 `dicts.json`（sha/size 与实际产物一致）。
- [x] P1.2 新语料 OOV 挖掘
  - `tools/mine_lexicon.cpp`：2–3 字 ngram + min-PMI + 边界熵 + 全语料复核；参数 `--budget 1.2e8 --min-freq 15 --min-full 30 --min-coh 1.3 --min-ent 1.3`，全语料 45 秒出 41,383 条候选 → `build/lexicon_candidates.tsv`。
  - 结论：候选精度低（几乎全是跨词碎片，传统字夹杂），只留作词根池；未直接入典。
- [x] P1.3 领域词表
  - `data/lexicon_extra.txt`：158 个现代通用新词（AI / 汽车 / 游戏 / 影视 / 流行语），权重 `max(95, log10(count+1)×100)`。
  - `data/lexicon_domain.txt`：121 个梦幻西游 + 直播/B站运营词，权重 `max(120, log10(count+1)×100)`。
  - `tools/count_words.cpp`（Trie 版，支持长词）负责语料复核计数。
- [x] P1.4 合入并重建、回归
  - 词表 949,951 → 950,230 条（+279），拼音键 643,882；`base.fst` 7,504,131 字节；`candidates.bin` 14,401,401；`keys.bin` 10,402,831；`abbrev.bin` 4,747,821（181,367 键 / 495,325 条）；`initial.bin` 12,782；`bigram_seed.bin` 2,845,956。
  - `manifest.json` 6 个文件 size/sha256 更新，`verify_manifest.py` 9/9 一致。
  - 全量测试通过：`test_regress` 429/0、`test_english` 95/0、`test_pro` 54/0、`run_tests.sh` 全步骤通过（`exit=0`）。
  - 探针覆盖：现代通用 608 个 缺 187 → 15；游戏/直播 297 个 缺 123 → 2。

**本轮遗留（进 P5 排序标定解决）**

- 整词能命中但同音词里排不进首位：`wukai` 五开第 2（武凯第 1）、`dajin` 打金第 7、`fengyao` 封妖第 4、`lingshi` 灵饰第 9、`fushi` 符石 12 名开外、`touliu` 投流第 2（偷溜第 1）、`qianchuan` 千川第 2（前传第 1）。根因是权重口径未统一（语料 log10 词频 vs 人名/通用词旧权重），以及领域词还没走 pro 词库/场景加权。
- 已验证首位命中的：大模型、大语言模型、王者荣耀、显眼包、尊嘟假嘟、崩坏星穹铁道、藏宝阁、须弥真言、无级别、口播、完播率、十八门派、抓鬼、红薯（修复后）。
- 下一步建议顺序：先做 P0 评测基线（`gen_eval_set.py` + `eval_ime.py`，半天内出数），再做 P2（10.37 亿字重跑 ngram）。（2026-12-28 已完成，见下方 P0 执行记录）

## P2 执行记录（2026-12-28，10.37 亿字重跑 ngram / unigram）

- [x] P2.1–P2.2 用新词表在 12 个 `corpus_*.txt` 上重跑 `ngram_builder`，参数按计划（120 万对 / 80 万三元组 / tri-top 10 万 / tri-min-count 4）；13 分 04 秒 / 峰值 8.4 GB / swap 0；三份产物与 manifest 已更新。
- [x] P2.3 留出集复评：bigram 54.73% → 57.27%，trigram 17.77% → 17.98%。
- [ ] P2.4 按域分层 / 换选表准则（trigram 目标 30% 未达成，原因见 P2 实测）。
- [ ] P3 读音级模型（未开始）。
- README 的数字（28.6 万词 / 4.83 亿字 / 覆盖率表）本轮未同步，留在 P6 收官统一更新。

## P4 执行记录（2026-12-28，整句召回与输出条数）

- [x] 放宽全拼整句 DP 剪枝：`kSentTopW` 24→48、`kSentStates` 20→64、`kSentPerWord` 3→6、`kSentAltMargin` 1.80→2.50；声母整句门槛拆出独立 `kInitAltMargin=1.80`（不跟着放）。nbest 召回 76.63% → 81.24%。
- [x] 整句入窗条数：`kUnifiedSents` 4→16（DP 池），`kUnifiedSentOut=10`（实际输出 10 条，给纠错/声母整句/词组/混拼/模糊留位）；最优整句分 < `-0.50` 时收缩到 4 条（typo 垃圾整句场景把第 5 名以后还给整串纠正）。
- [x] `tools/eval_ime.py`：`find_ort()` 补仓库内 `platforms/android/.../onnxruntime/include`，找不到时默认报错（`DAPENG_EVAL_NO_RERANK=1` 才跳过）——此前 `/tmp/ort-dev` 被清后会静默编译出无重排的评测二进制，数字不可比。
- 评测（997 句，无上下文 / 带上文；`docs/EVAL_BASELINE.md` 已刷新）：
  - 全拼 top-1 63.19→64.69（+1.50pp）/ 63.99→65.60（+1.61pp）；top-5 73.22→77.93（+4.71pp）/ 73.12→77.73（+4.61pp）；nbest 76.63→81.24（+4.61pp）。
  - 邻键错（typo）top-1 7.82→7.92；top-5 12.04→10.43（−1.61pp，16 条整句挤占中段的代价，低分收缩已挽回 +1.5pp）；top-16 12.34→12.44。
  - 简拼/混拼不变（6.02 / 9.23）；词级 top-1 94.20 / top-9 100.00 不变。
  - 全套评测耗时 2m51s → 3m31s（+23%）；`test/run_tests.sh` 全量通过。
- 证伪/未采用（记档备查）：
  - 前驱多样性 `kPredCap`：predcap=1/2 让 50 例漏召回命中从 25 掉到 17，删。
  - 声母整句 beam 256→1024（配合每边 16→32 候选）：nbest 10.13→11.74 / 14.34→16.05，但耗时 4–8 倍；瓶颈是 beam 按总分截断 + 每边 8 候选，不是缺边，不设默认。
  - 低分整句时让 `ime_query_correct` 提前：阈值 −0.3 时 typo top-1 +1.1pp 但 full top-1 −0.60pp，弃。
  - 8M LM 重排上限（K=32 池，空上下文）：默认 DP 池 LM 54.46% < PMI 55.67%（小池不赚）；dp64 池 64.99%、dp160 67.30%、dp300 68.61%（扩池后 LM 才明显收益）；置信门 0.30 在空上下文掉点。
- [ ] 未做：LM 重训/上下文 128–192（第 4 条）、whole_word 二选一重排、简拼/混拼重排、置信门与权重网格搜索（第 3/5 条）。

## P0 执行记录（2026-12-28，评测基线）

- [x] `tools/gen_eval_set.py` + `eval/eval_set.jsonl`（997 句）+ `eval/eval_words.tsv`（500 词）。
- [x] `tools/eval_ime.cpp`（带神经重排编译，批量走 `ime_query_unified` / 整句 API）+ `tools/eval_ime.py`（指标 + A/B/C/D 归因 + 自动写报告）。
- [x] `docs/EVAL_BASELINE.md` 基线报告：全拼 top-1 63.29%（无上下文）/ 64.09%（有上下文），词级 top-1 94.2% / top-9 100%；简拼 6.0%、混拼 9.3%、邻键错 7.8% 且归因以 A 召回为主。
- 复现：`python3 tools/eval_ime.py`（约 2 分 50 秒，其中引擎推理 120 秒）；二次运行结果一致。
- 注意：`~/.local/share/dapengime/pro/enabled.txt` 若存在且只含 `english`，会让引擎停用全部 pro 词库并污染 `test_pro`；评测脚本已隔离 `XDG_DATA_HOME`。测试环境里该文件仍需不存在。

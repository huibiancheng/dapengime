#ifndef IME_CORE_H
#define IME_CORE_H

/*
 * IME Core - C ABI
 * 跨平台的中文输入法核心引擎：FST 词典查询 + 用户词频覆盖 + 排序
 *
 * 只暴露纯 C 接口，Windows TSF / Android JNI / iOS Swift 均可直接调用。
 */

#ifdef _WIN32
#  define IME_API __declspec(dllexport)
#else
#  define IME_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* 查询模式 */
#define IME_QUERY_PREFIX 0   /* 前缀查询：按输入拼音逐步收集候选（输入法默认） */
#define IME_QUERY_EXACT  1   /* 精确查询：只返回完整拼音对应的候选 */
#define IME_QUERY_FUZZY  2   /* 模糊查询：编辑距离 <= max_edit 的所有候选 */

/* 候选词结构（纯 C 布局，固定大小，方便跨语言传递） */
typedef struct ImeCandidate {
    char  word[64];     /* UTF-8 编码的候选词 */
    float weight;       /* 最终权重（已合并用户词频），越大越靠前 */
    int   is_user;      /* 1 = 用户词频覆盖过 */
    int   pinyin_len;   /* 选中该词应消耗的拼音字符数；负数 = 只上屏不学词
                           （纯英文候选、表情、模糊命中等），绝对值仍是消耗字符数 */
} ImeCandidate;

/* 不透明引擎句柄 */
typedef struct ImeEngine ImeEngine;

/*
 * 打开引擎
 *   fst_path   : 不可变词典 base.fst（FST 结构）
 *   keys_path  : 拼音 key 索引 candidates.bin.keys
 *   cand_path  : 候选表 candidates.bin
 *   user_path  : 用户词频文件（可写，UTF-8 文本，每行 "拼音\t词\t次数"）；
 *                传 NULL 表示不启用用户词典
 * 返回 NULL 表示失败，可用 ime_last_error() 查看原因
 */
IME_API ImeEngine* ime_open(const char* fst_path,
                            const char* keys_path,
                            const char* cand_path,
                            const char* user_path);

/*
 * 清空用户词库：删除用户词 WAL/快照与用户 bigram 文件，并把内存词库
 * 重开成空（声母索引随之失效重建）。设置页「清空用户词库」专用——
 * 引擎是长活进程，光删文件不清内存的话，旧词频会被原样写回磁盘。
 * 必须在引擎 api_mutex 外调用即可（内部自锁）；调用方需保证没有并发
 * 学习写入（与 ime_learn 同一把锁串行）。
 */
IME_API void ime_user_wipe(ImeEngine* eng);

/*
 * 查询候选
 *   pinyin      : 输入拼音（ASCII，如 "zhongwen"）
 *   mode        : IME_QUERY_*
 *   max_edit    : 仅 FUZZY 模式有效，0/1/2/3
 *   max_results : 最多返回多少条
 *   out         : 调用者分配的数组
 * 返回实际写入 out 的条数（<= max_results）
 */
IME_API int ime_query(ImeEngine* eng,
                      const char* pinyin,
                      int mode,
                      int max_edit,
                      int max_results,
                      ImeCandidate* out);

/* 分阶段候选查询：
 *   "匹配"指字数匹配而非拼音完全相等（went 也能匹配 问题/问陶 等二字词）。
 *   按音节单位找最长的可靠前缀，先列该前缀对应字数的词，再追加首音节单字。
 *   每个返回候选的 pinyin_len 表示选中后应消耗的拼音字符数。
 *   pinyin : 当前剩余输入拼音
 *   out    : 调用者分配数组
 *   max    : 最多返回条数（建议 >= 6）
 * 返回实际条数。
 */
IME_API int ime_query_phrase(ImeEngine* eng,
                             const char* pinyin,
                             int max_results,
                             ImeCandidate* out);

/* 简拼查询：只打声母（"nh" → 你好、"zg" → 中国）
 *   abbrev : 纯小写字母串，长度 2..12；含其它字符一律返回 0
 *   索引文件 abbrev.bin 与候选表同目录，缺失时返回 0（功能自动关闭）
 *   返回候选的 pinyin_len = 该词的字数，即"应消耗几个声母字母"，
 *   所以打 nhma 选中 你好 后只剩 ma，可以继续拼下一个词。
 */
IME_API int ime_query_abbrev(ImeEngine* eng,
                             const char* abbrev,
                             int max_results,
                             ImeCandidate* out);

/* 声母整句：整串只打声母/首字母，直接解出一句话
 *   "wsm"  → 为什么
 *   "zgrm" → 中国人民
 *   "wan"  → 我爱你
 *
 * 与 ime_query_abbrev 的区别：abbrev 只查"整串恰好是一个词"的键；
 * 这里把输入当成一条位置词格——每个字母区间都可以是一个词（2 个字母起查
 * abbrev.bin，1 个字母查 initial.bin），用 beam 搜索在所有切分里找总分最高
 * 的若干条完整路径，一次吃完整个输入。
 *
 * 也支持混打：区间前缀是完整拼音、后缀是声母时（"weishenm" = wei|shen|m），
 * 折成声母键查索引，再用候选自带的拼音校验前缀确实按全拼出现。
 *
 * 打分 = Σ[ log10(词权+1) − 段成本(单字 1.2，多字 2.0)
 *            + 上下文加分(前词→本词) + 最近用词 0.35 ]
 *
 *   initials    : 纯小写字母串，长度 2..24；含其它字符返回 0
 *   max_results : 最多返回几条整句（建议 1~3）
 *   返回候选的 pinyin_len = 整串长度（选中即吃掉全部输入），
 *   weight 为解码总分（仅供排序，不是词频）。
 *   initial.bin 缺失时自动跳过单字边，功能降级但不报错。
 */
IME_API int ime_query_abbrev_sentence(ImeEngine* eng,
                                      const char* initials,
                                      int max_results,
                                      ImeCandidate* out);

/* 统一候选入口（所有平台外壳都只调这一个，禁止各自拼装）：
 * 依次合并 声母整句 → 整句 → 整词 → 混拼，按词去重，最多 max_results 条。
 * 纯小写字母才尝试整句/声母整句/混拼；其它输入只走整词。
 * 纯英文候选（纯小写 a-z）的 pinyin_len 为负数：只上屏不学词，
 * 绝对值仍是选中消耗的字母数；直调宿主无需自行翻号。
 * 优先级写死在核心里，平台差异不会再有。
 */
IME_API int ime_query_unified(ImeEngine* eng,
                              const char* input,
                              int max_results,
                              ImeCandidate* out);

/* 九宫格（T9）查询：输入是手机九宫格上的 2..9 数字键序列
 *   "7464" → ping / qing / … 的所有候选（平、苹果、评价…）
 *   "7426" → pian / pi'an 两类读法一起给（片、平安）
 *
 * 不依赖额外索引文件：数字串按内置 401 音节表展开成所有合法拼音串，
 * 再逐个走前缀查询。展开 15us、整次查询 2~5ms，比新增一份几 MB 的
 * t9.bin 划算——这个输入法已经 42MB 了。
 *
 * 用户若用这串数字学过词（九宫格学词就记数字键），会置顶在最前。
 *
 *   digits      : 只含 2..9 的串，长度 1..24；含其它字符返回 0
 *   max_results : 建议 8~20
 *   返回候选的 pinyin_len = 数字串长度（选中即吃掉整串）
 */
IME_API int ime_query_t9(ImeEngine* eng,
                         const char* digits,
                         int max_results,
                         ImeCandidate* out);

/* 九宫格学词反查：数字串 + 选中的词 → 该词的拼音键。
 *
 * 九宫格一次按完整串，用户选中"苹果"时，输入法并不知道他刚才读的是
 * ping 还是 qing。而用户词库的键必须是真拼音（数字键会被用户词校验挡掉，
 * 学不进去），所以选词时反查一次：先在展开的精确键里找，找不到再退到
 * 前缀键（打 7464 就选了"苹果"的情形，按简拼学）。
 *
 *   out : 至少 32 字节；返回写出的拼音长度，0 = 找不到（不该学词）
 */
IME_API int ime_query_t9_pinyin(ImeEngine* eng,
                                const char* digits,
                                const char* word,
                                char* out,
                                int cap);

/* 混拼查询：前面若干音节打全拼，后面每个音节只打声母
 *   "fenghl"    → 风火轮 (feng|huo|lun)
 *   "fenghuol"  → 风火轮 (同上，前缀更长)
 *   "zhongguor" → 中国人 (zhong|guo|ren)
 *
 * 实现不依赖额外索引文件：取输入里最长的"能完整切成音节"的前缀，
 * 在 FST 上做前缀遍历拿到所有匹配的词键，再把每个键的剩余拼音切成
 * 与剩余字母数相同的音节，比首字母串是否相等。
 *
 * 返回候选的 pinyin_len = 整个输入的长度（混拼一次吃掉全部字母）。
 */
IME_API int ime_query_mix(ImeEngine* eng,
                          const char* input,
                          int max_results,
                          ImeCandidate* out);

/* 拼错纠正：整串只拼出一堆单字时，按编辑距离找回最可能的整词
 *   典型场景：想打"凤凰岭"(fenghuangling)，打成 fenghangling（漏一个 u）。
 *   整串恰好能切成 feng|hang|ling，全拼于是只给出"风/航/令"一屏单字。
 *
 *   内部自检：整串不能已是词典键、必须能切成 2~6 个完整音节（末尾半音节
 *   视为"还在打字"），命中词的字数必须等于音节数。编辑距离 1→2→3 递进，
 *   前一级有结果即返回。
 *
 *   input       : 整串拼音（纯小写）
 *   max_results : 最多返回条数（建议 8~16）
 *   返回候选的 pinyin_len = 整串长度（选中即吃掉全部输入）。
 *   调用方应先确认"当前候选全是单字"，否则正常输入也会被纠正词抢占前排。
 */
IME_API int ime_query_correct(ImeEngine* eng,
                              const char* input,
                              int max_results,
                              ImeCandidate* out);

/* 整句组句：把整串拼音解码成一句最可能的中文
 *   "womenmingtianxiawusandiankaihui" → 我们明天下午三点开会
 *
 *   与 ime_query_phrase 的区别：phrase 只决定"第一段该切多长"，交给用户
 *   一段段选；sentence 把切分和选词放在同一个 Viterbi 里一起决策，
 *   一次给出整句，按一次空格就能上屏。
 *
 *   字母级 DAG：节点是字母位置，边是"这段拼音对应的一个词"。同一串拼音
 *   允许多种音节切分同时参与竞争（women → wo|men 或 wo|meng），由打分
 *   决定谁赢，而不是靠固定的最长匹配规则。
 *
 *   打分 = Σ[ unigram(词频) − 每段固定成本 ] + 用户 bigram(前词→本词)
 *   段成本让"用词"优于"逐字"，bigram 用用户自己的用词习惯消歧。
 *
 *   pinyin      : 纯小写拼音串，长度 4..32；整串必须能被完整解码，
 *                 解不全（还在打字/打错）返回 0，交给 phrase 走老路
 *   max_results : 最多返回几条整句（建议 1~3）
 *   返回候选的 pinyin_len = 整串长度（选中即吃掉全部输入）
 */
IME_API int ime_query_sentence(ImeEngine* eng,
                               const char* pinyin,
                               int max_results,
                               ImeCandidate* out);

/*
 * 查询表情候选（数据来自同目录 emoji.bin，缺失时返回 0）
 *   query       : 关键词，ASCII 拼音/英文（如 "weixiao" / "rose"）或中文
 *   max_results : 最多返回多少条
 *   out         : word 为 UTF-8 表情，pinyin_len 固定 0，weight 为匹配分
 * 返回实际条数。表情不参与文字候选排序，也不会被学进用户词库。
 */
IME_API int ime_query_emoji(ImeEngine* eng,
                            const char* query,
                            int max_results,
                            ImeCandidate* out);

/* 清掉"上一个上屏词"，用于跨应用/换焦点时断开 bigram 上下文 */
IME_API void ime_break_context(ImeEngine* eng);

/* 切分拼音流为音节序列（逐字选字用）
 *   pinyin      : 连续拼音（ASCII，如 "zhongguo"）
 *   out         : 调用者分配的字符串数组，每个元素拷贝一个音节（需 >=32 字节）
 *   max_syllables : out 最多容纳多少个音节
 * 返回实际切出的音节数。贪心最长匹配 + 回溯，处理 xian→xian 与 xi+an 歧义。
 */
IME_API int ime_split_syllables(const char* pinyin,
                                char out[][32],
                                int max_syllables);

/*
 * 学习：用户选择了某个候选词，累加词频
 *   delta : 通常传 1.0f
 *
 * 纯英文词（纯小写 a-z）只上屏不学词：入口直接忽略，不进用户词库、
 * 不记 bigram——与 ImeSession 选词层的拦截一致，直调
 * ime_query_unified 的宿主同样受保护。android/java 这类带符号的
 * ASCII 词条不受影响。
 */
IME_API void ime_learn(ImeEngine* eng,
                       const char* pinyin,
                       const char* word,
                       float delta);

/* 学习整句（声母整句上屏时调用）
 *   initials : 上屏时用的声母串（与 ime_query_abbrev_sentence 的输入一致）
 *   sentence : 实际选中的整句
 *
 * 重跑解码器找到与 sentence 文本相同的那条路径，按解码出的词序列逐对写
 * 用户 bigram（"在/再"这类同音字靠它消歧），并把整句以 initials 为键写进
 * 用户词库，下次同样的声母串直接置顶。
 * 找不到对应路径时退回 ime_learn（只记一条整句）。
 * sentence 是纯英文词时同样忽略（只上屏不学词）。
 */
IME_API void ime_learn_abbrev_sentence(ImeEngine* eng,
                                       const char* initials,
                                       const char* sentence,
                                       float delta);

/* 取上次错误（线程内静态，仅用于诊断） */
IME_API const char* ime_last_error(void);

/* 关闭引擎并释放所有映射/内存 */
IME_API void ime_close(ImeEngine* eng);

#ifdef __cplusplus
}
#endif

#endif /* IME_CORE_H */

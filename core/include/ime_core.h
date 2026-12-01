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
    int   pinyin_len;   /* 选中该词应消耗的拼音字符数（ime_query_phrase 返回） */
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
 * 查询候选
 *   pinyin      : 输入拼音（ASCII，如 "zhongwen"）
 *   mode        : IME_QUERY_*
 *   max_edit    : 仅 FUZZY 模式有效，0/1/2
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
 */
IME_API void ime_learn(ImeEngine* eng,
                       const char* pinyin,
                       const char* word,
                       float delta);

/* 取上次错误（线程内静态，仅用于诊断） */
IME_API const char* ime_last_error(void);

/* 关闭引擎并释放所有映射/内存 */
IME_API void ime_close(ImeEngine* eng);

#ifdef __cplusplus
}
#endif

#endif /* IME_CORE_H */

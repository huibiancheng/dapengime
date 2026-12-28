#include "ime_core.h"
#include "ime_emoji.h"
#include "ime_filemap.h"
#include "ime_fst.h"
#include "ime_syllables.h"
#include "ime_t9.h"
#include "ime_user_trie.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <new>
#include <sstream>
#include <string_view>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ime_internal.h"

extern "C" {

static const SyllableIndex& GetSyllableIndex() {
    static SyllableIndex idx;
    return idx;
}

/* ================== 整句组句：字母级 DAG + Viterbi ================== */

/* 打分常量。直接拿 log10(freq) 当分数（词权减 10000 再除 100 就是它），
   不再压扁——压扁会毁掉区分度：0.25 倍尺度下"钱"(3.80) 和"奇案"(2.79)
   只差 0.25，任何单字惩罚都同时调不动这两个比较。

   两个成本项的作用：
   - kSentSegCost 每段固定 3.0，让"N 个单字"比"一个 N 字词"贵很多；
     这叫长度先验，等价于对词数取对数惩罚。
   - kSentSinglePen 单字再罚 1.0，补偿"字频 vs 词频"的量纲差：
     单字权重是字频，多字词是词频，两者不可直接相加。
     合起来：2 单字 ≈ 2w−8，2 字词 ≈ w'−3，所以 w' > 2w−5 的词才配当词。
     实测：钱(3.80) 赢 奇案(2.79)，下午(4.44) 赢 下+无(7.79)，
     但生僻的"下无"(1.81) 输给 下+无 —— 词频门槛落在 10^3 附近。 */
const float kSentSegCost   = 3.80f;   /* 每段固定成本 */
const float kSentSinglePen = 1.20f;   /* 单字额外惩罚 */
const float kSentBiScale   = 1.20f;   /* 用户 bigram 权重 */
const float kSentSeedScale = 0.30f;   /* 字级种子搭配权重（0.5/3） */
const float kSentSeedMax   = 0.80f;   /* 种子封顶：只够翻转 0.1 量级的接近候选 */
const float kSentWordScale = 0.60f;   /* 语料词级搭配权重 */
const float kSentWordMax   = 2.20f;   /* 词级搭配封顶：防止极端 PMI 霸榜 */
const float kSentCliticPen = 0.80f;   /* 附着助词单字的额外惩罚 */
const float kSentTailBonus = 0.60f;   /* 句末语气词的加分 */

/* 句末语气词：中文句子的收尾绝大多数落在这些字上。
   "吃饭吧"和"吃饭把"在词频上只差 0.03，全靠这条位置先验分开。 */
bool IsTailParticle(const std::string& w) {
    static const char* kTails[] = {
        "吗", "吧", "呢", "啊", "呀", "哦", "嘛", "么", "啦", "咯", "呗", "了",
    };
    for (const char* c : kTails) {
        if (w == c) return true;
    }
    return false;
}
const float kSentLenBonus  = 0.35f;   /* 每多一个字给的长度奖励 */
const float kSentLowFreq   = 4.30f;   /* 二字词的可信词频下限（log10） */
const float kSentLowPen    = 1.20f;   /* 低于门槛时每 0.01 个 log10 罚 0.012 */
const int   kSentSpanMax  = 24;      /* 一条边最多覆盖 24 个字母（4 音节） */
/* DP beam 宽度。桌面用 P4 放宽档（48/64/6）；移动端（构建时定义
   DAPENGIME_MOBILE）CPU 弱、syscall 贵，收到半档（32/32/4）换约一半的
   转移量。P4 评测显示 top-1 提升主要由"整句入窗 16 条"驱动，beam 宽度
   主要影响 n-best 召回，移动端这半档的 top-1 损失很小。两档都仍可被
   DAPENG_SENT_TOPW/STATES/PERWORD 环境变量覆盖（调参/评测用）。 */
#ifdef DAPENGIME_MOBILE
const int   kSentTopW     = 32;      /* 每个区间最多取几条词 */
const int   kSentStates   = 32;      /* 每个位置最多保留几个状态 */
const int   kSentPerWord  = 4;       /* 同一个词在同一位置最多留几条前驱 */
#else
const int   kSentTopW     = 48;      /* 每个区间最多取几条词 */
const int   kSentStates   = 64;      /* 每个位置最多保留几个状态 */
const int   kSentPerWord  = 6;       /* 同一个词在同一位置最多留几条前驱（K-best 要能分叉） */
#endif
const int   kSentMaxChars = 20;      /* 单个词最多 20 字（与短语 DP 一致） */
/* 备选断句的分数门槛：比最优差超过这个分数就不给。
   差 2 分以上基本是"硬凑出来的另一种切法"——jintianbangnizuodianshenme
   的最优是「今天帮你做点什么」，第二名「今天帮你做的按什么」差 2.04，
   属于靠 的/按 拼出来的病句。真歧义（这是/这时、吃饭吧/吃饭把）差值
   都在 0.1~0.8，不会被这条挡掉。

   P4 调参结论（eval/eval_set 997 句）：24/20/3/1.80 下 nbest 召回 76.6%，
   放宽到 48/64/6/2.50 后 nbest 81.2%、top-1 63.2→64.7（配合 unified 取
   16 条整句）。再宽到 64/160/8/3.0 或 64/300/12/4.0 只多 +0.1~0.2pp，
   单句耗时代价 3-4 倍，因此停在 48/64/6/2.50。 */
const float kSentAltMargin = 2.50f;
/* 声母整句的备选门槛独立于全拼：P4 扫描显示加大 beam 对声母串收益极小
   （10.1→11.7% nbest 却要 4 倍耗时），默认保持原来的 1.80 不随之放宽。 */
const float kInitAltMargin = 1.80f;

/* 调参用环境变量（仅在显式设置时生效，生产默认值仍是上面的常量）。 */
static int SentEnvInt(const char* name, int def) {
    const char* v = std::getenv(name);
    return (v && *v) ? std::atoi(v) : def;
}
static float SentEnvFloat(const char* name, float def) {
    const char* v = std::getenv(name);
    return (v && *v) ? (float)std::atof(v) : def;
}

/* s 能否恰好切成 n 个完整音节。带 (位置, 剩余个数) 记忆化。

   但有一条例外，也是中文输入法约定俗成的规则：**整串本身就是一个合法音节时，
   不许再切成多个音节**。
     qie  → 切/且，不是 qi|e（企鹅）
     xian → 先/线，不是 xi|an（西安）
   想按两音节打，用户必须显式写 qi'e / xi'an（见 BuildSyllableGrid）。
   没有这条约束时，"woyaoxian" 的候选第一名会是「我要西岸/我要西安」，
   把最自然的那句「我要先」挤到第三。 */
bool CanSplitNRec(const std::string& s, size_t pos, int left,
                  std::vector<signed char>& memo, int W) {
    if (pos >= s.size()) return left == 0;
    if (left <= 0) return false;
    signed char& m = memo[pos * W + left];
    if (m >= 0) return m != 0;
    bool ok = false;
    for (size_t len = 6; len >= 1 && !ok; --len) {
        if (pos + len > s.size()) continue;
        if (!SyllableIndex::IsSyllable(s, pos, len)) continue;
        if (CanSplitNRec(s, pos + len, left - 1, memo, W)) ok = true;
    }
    m = ok ? 1 : 0;
    return ok;
}

bool CanSplitN(const std::string& s, int n) {
    if (n <= 0 || n > 8) return false;
    if (n > 1 && SyllableIndex::IsSyllable(s, 0, s.size())) return false;
    const int W = n + 1;
    std::vector<signed char> memo((s.size() + 1) * W, -1);
    return CanSplitNRec(s, 0, n, memo, W);
}

struct SentState {
    float score;
    int   word_id;     /* 词池下标，-1 = 句首 */
    int   from;        /* 起点字母位置 */
    int   prev_state;  /* dp[from] 里的下标，-1 = 句首 */
};

/* 纯附着助词：几乎不会独立成词，但字频极高（"的"5.35 减掉段成本还净赚
   1.35），不压住的话"几点了"会被拆成"给的按了"——因为"的"把分数拉满了。
   只罚这一类，不动"是/我/不"这些真能独立成词的高频字。 */
bool IsCliticChar(const std::string& w) {
    /* 只放"结构性附着成分"：的/了/着/地/得/们 几乎不独立成词，
       而字频极高（的 5.35），不压住就会把句子拆散。
       句末语气词（吧/吗/呢/啊…）不在这里——它们本来就在句尾，
       再罚一次会和 IsTailParticle 的加分互相抵消，
       实测「吃饭吧」就这样输给「吃饭把」。 */
    static const char* kClitics[] = {
        "的", "了", "着", "地", "得", "们",
    };
    for (const char* c : kClitics) {
        if (w == c) return true;
    }
    return false;
}

/* 取 UTF-8 串的首字/末字，用于字级 fallback */
std::string FirstUtf8Char(const std::string& s) {
    if (s.empty()) return std::string();
    size_t n = 1;
    unsigned char c = (unsigned char)s[0];
    if (c >= 0xF0) n = 4;
    else if (c >= 0xE0) n = 3;
    else if (c >= 0xC0) n = 2;
    if (n > s.size()) n = s.size();
    return s.substr(0, n);
}

std::string LastUtf8Char(const std::string& s) {
    if (s.empty()) return std::string();
    size_t i = s.size() - 1;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) --i;
    return s.substr(i);
}

/* 单个 UTF-8 字符 → Unicode 码点；非法/空返回 0。种子索引只收 BMP。 */
uint32_t Utf8Codepoint(const std::string& s) {
    if (s.empty()) return 0;
    const unsigned char* p = (const unsigned char*)s.data();
    size_t n = s.size();
    if (p[0] < 0x80) return p[0];
    if ((p[0] & 0xE0) == 0xC0 && n >= 2)
        return ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
    if ((p[0] & 0xF0) == 0xE0 && n >= 3)
        return ((uint32_t)(p[0] & 0x0F) << 12) |
               ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    if ((p[0] & 0xF8) == 0xF0 && n >= 4)
        return ((uint32_t)(p[0] & 0x07) << 18) |
               ((uint32_t)(p[1] & 0x3F) << 12) |
               ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
    return 0;
}

/* 上下文加分：用户 bigram → 语料词级搭配 → 字级种子（只兜底单字对）。

   顺序即优先级：用户学过的最准；语料统计补上"中国|人民 / 中国|人们"
   这种多字词之间的搭配；字级种子只在两个都是单字时用，补句首等
   没有左上下文的场景。 */
/* 一对相邻词的搭配强度，按来源加权但**不封顶**。
   DP 里必须封顶（前缀分数会一直接着比，一条极端 PMI 能把整条路径带偏），
   n-best 重排里可以放开（只剩几条完整句子在比）。两个地方共用这一处
   定义，封顶规则只写在 ContextBonus 里，避免两套强度各说各话。 */
struct PairContext {
    float score;   /* 加权强度 */
    float cap;     /* DP 用的封顶值 */
};

PairContext PairContextOf(ImeEngine* eng, const std::string& prev,
                          const std::string& cur) {
    PairContext pc{0.0f, 0.0f};
    if (!eng->bigram.empty()) {
        auto it = eng->bigram.find(prev + '\x01' + cur);
        if (it != eng->bigram.end()) {
            pc.score = kSentBiScale * std::log10(1.0f + it->second);
            pc.cap = pc.score;              /* 用户 bigram 不封顶 */
            return pc;
        }
    }
    /* 词级搭配表只收 PMI 为正的词对，命中即加分；表里没有 = 没有证据，
       不加不减，继续看单字种子。 */
    float wscore = 0.0f;
    if (eng->word_bin.lookup(prev, cur, &wscore)) {
        pc.score = kSentWordScale * wscore > 0.0f ? kSentWordScale * wscore : 0.0f;
        pc.cap = kSentWordMax;
        return pc;
    }
    /* 字级种子只用在"两个都是单字"的相邻位置，并且权重压得很小。
       放开成任意词对会出事：词库挖出的字对天然是"词内搭配"
       （西+安、机+电），拿去给多字词加分就会把"现在"拆成"西安在"、
       把"天气"拆成"体安其"。而单字相邻处恰好是最需要上下文的地方
       （这是/这时、请/青、几/机），且这些候选的词频差往往只有 0.1 量级，
       0.5 的封顶刚好够翻转它们，不足以掀翻更远的差距。 */
    if (Utf8CharCount(prev) != 1 || Utf8CharCount(cur) != 1) return pc;
    const std::string pc_ch = LastUtf8Char(prev);
    const std::string cc = FirstUtf8Char(cur);
    float cnt = 0.0f;
    bool hit = false;
    if (eng->seed_bin.valid()) {
        hit = eng->seed_bin.lookup(Utf8Codepoint(pc_ch), Utf8Codepoint(cc), &cnt);
    } else {
        auto jt = eng->seed_bi.find(pc_ch + '\x01' + cc);
        if (jt != eng->seed_bi.end()) { hit = true; cnt = jt->second; }
    }
    if (!hit) return pc;
    pc.score = kSentSeedScale * std::log10(1.0f + cnt);
    pc.cap = kSentSeedMax;
    return pc;
}

float ContextBonus(ImeEngine* eng, const std::string& prev, const std::string& cur) {
    PairContext pc = PairContextOf(eng, prev, cur);
    float s = pc.score > pc.cap ? pc.cap : pc.score;
    return s > 0.0f ? s : 0.0f;
}

/* ============ 整句 n-best 重排 ============ */

/* DP 里的搭配加分是"边"级的、带封顶的：一条边只看得到前一个词，而且必须
   封顶，否则前缀分数会被一条极端 PMI 带偏。解码完只剩几条完整句子，
   这里可以补 DP 结构上做不到的两件事：
     1) 不封顶的搭配强度（DP 里被 kSentWordMax 削掉的那部分）；
     2) 三元搭配（now-1, now），DP 完全看不到——「现在|几点|了」这种
        靠相邻两个词都对不上、必须看三个词才能定的错，只有这一层能救。
   两项都取**平均**而不是求和：所有候选覆盖的输入相同，但切出的词数不同，
   求和会让"词多 / 边多"本身变成加分项，把段成本先验顶掉。 */
const float kRerankPairW  = 0.45f;   /* 平均二元搭配强度权重 */
const float kRerankTriW   = 0.60f;   /* 平均三元搭配强度权重 */
const float kRerankTriMax = 1.60f;   /* 单条三元搭配封顶：别让一条怪搭配掀翻整句 */

float SentenceContextScore(ImeEngine* eng, const std::vector<std::string>& words) {
    const size_t n = words.size();
    if (n < 2) return 0.0f;
    float pair_sum = 0.0f;
    for (size_t i = 1; i < n; ++i) {
        pair_sum += PairContextOf(eng, words[i - 1], words[i]).score;
    }
    float v = kRerankPairW * (pair_sum / (float)(n - 1));
    if (n >= 3 && eng->word_tri.valid()) {
        float tri_sum = 0.0f;
        for (size_t i = 2; i < n; ++i) {
            float s = 0.0f;
            if (eng->word_tri.lookup(words[i - 2], words[i - 1], words[i], &s)) {
                tri_sum += (s > kRerankTriMax ? kRerankTriMax : s);
            }
        }
        v += kRerankTriW * (tri_sum / (float)(n - 2));
    }
    return v;
}

/* 词的"紧密度"：词内相邻字的字级搭配计数（取 log）之和。
   两个候选首词相同、分数又接近时，用它打破平手——例如声母串 mihss 的
   "模糊搜索" 与 "模糊损失" 都合法，单看词频 损失 更高，但 搜索 本身
   是更紧的搭配。只作近分内的次级排序，不改变明显更优的候选顺序。 */
float WordTightness(ImeEngine* eng, const std::string& word) {
    std::vector<std::string> chars;
    for (size_t i = 0; i < word.size();) {
        unsigned char c = (unsigned char)word[i];
        int len = 1;
        if (c >= 0xF0) len = 4;
        else if (c >= 0xE0) len = 3;
        else if (c >= 0xC0) len = 2;
        chars.push_back(word.substr(i, (size_t)len));
        i += (size_t)len;
    }
    float sum = 0.0f;
    for (size_t i = 0; i + 1 < chars.size(); ++i) {
        float cnt = 0.0f;
        bool hit = false;
        if (eng->seed_bin.valid()) {
            hit = eng->seed_bin.lookup(Utf8Codepoint(chars[i]),
                                       Utf8Codepoint(chars[i + 1]), &cnt);
        } else {
            auto it = eng->seed_bi.find(chars[i] + '\x01' + chars[i + 1]);
            if (it != eng->seed_bi.end()) { hit = true; cnt = it->second; }
        }
        if (hit && cnt > 0.0f) sum += std::log10(1.0f + cnt);
    }
    return sum;
}

/* 回溯切分：pos 为当前位置，尝试所有合法音节前缀，递归切剩余串。
 * 成功返回 true 并填充 out；失败返回 false。*/
static bool SplitRec(const std::string& s, size_t pos,
                     std::vector<std::string>& cur, int max_count) {
    if (pos >= s.size()) return true;
    if ((int)cur.size() >= max_count) return false;
    const SyllableIndex& idx = GetSyllableIndex();
    /* 按长度降序尝试（最长匹配优先） */
    for (size_t len = 6; len >= 1; --len) {
        if (pos + len > s.size()) continue;
        if (!SyllableIndex::IsSyllable(s, pos, len)) continue;
        cur.push_back(s.substr(pos, len));
        if (SplitRec(s, pos + len, cur, max_count)) return true;
        cur.pop_back();
    }
    return false;
}

/* ---- 混拼辅助 ---- */

/* s 从 pos 起能否完整切成若干音节。带记忆化：字符串最长 16，
   但 "a"/"e" 这类单字母音节会让朴素回溯指数膨胀。 */
static bool CanSplitAllRec(const std::string& s, size_t pos,
                           std::vector<signed char>& memo) {
    if (pos >= s.size()) return true;
    if (memo[pos] >= 0) return memo[pos] != 0;
    for (size_t len = 6; len >= 1; --len) {
        if (pos + len > s.size()) continue;
        if (!SyllableIndex::IsSyllable(s, pos, len)) continue;
        if (CanSplitAllRec(s, pos + len, memo)) {
            memo[pos] = 1;
            return true;
        }
    }
    memo[pos] = 0;
    return false;
}

bool CanSplitAll(const std::string& s) {
    std::vector<signed char> memo(s.size() + 1, -1);
    return CanSplitAllRec(s, 0, memo);
}

/* 枚举 s 的全部音节切分（xian → [xian] 与 [xi][an]）。
   混拼要试每种切分，因为它们折出的简拼键各不相同。 */
void EnumSplits(const std::string& s, size_t pos,
                       std::vector<std::string>& cur,
                       std::vector<std::vector<std::string>>* out, int cap) {
    if ((int)out->size() >= cap) return;
    if (pos >= s.size()) {
        out->push_back(cur);
        return;
    }
    for (size_t len = 6; len >= 1; --len) {
        if (pos + len > s.size()) continue;
        if (!SyllableIndex::IsSyllable(s, pos, len)) continue;
        cur.push_back(s.substr(pos, len));
        EnumSplits(s, pos + len, cur, out, cap);
        cur.pop_back();
    }
}

/* 切成音节单位：能完整切分就全是合法音节；否则前面尽量切出合法音节，
 * 剩余字母作为一个"半个音节"单位。went → wen|t，hello → he|llo。 */
/* 把拼音串切成音节单位。
   ' 是显式音节边界：xi'an 一定是 xi|an，qi'e 一定是 qi|e，不再靠猜。
   没有 ' 的地方按最长匹配贪心切（qie 是一个音节，fangan 是 fang|an）；
   末尾切不动的部分留成半音节（went 的 t），表示"还在打字"。 */
bool SplitUnits(const std::string& pinyin, std::vector<std::string>& parts) {
    std::vector<std::string> segs(1);
    for (char c : pinyin) {
        if (c == '\'') {
            if (!segs.back().empty()) segs.emplace_back();
            continue;
        }
        if (c >= 'a' && c <= 'z') segs.back().push_back(c);
    }
    bool any = false;
    for (const auto& seg : segs) {
        if (seg.empty()) continue;
        any = true;
        std::vector<std::string> pre;
        if (SplitRec(seg, 0, pre, 32)) {
            parts.insert(parts.end(), pre.begin(), pre.end());
            continue;
        }
        bool done = false;
        for (size_t len = seg.size() - 1; len >= 1; --len) {
            std::vector<std::string> p2;
            if (SplitRec(seg.substr(0, len), 0, p2, 32)) {
                parts.insert(parts.end(), p2.begin(), p2.end());
                parts.push_back(seg.substr(len));
                done = true;
                break;
            }
        }
        if (!done) parts.push_back(seg);
    }
    return any;
}

/* 输入 → 「去掉 ' 的字母串」+「音节边界网格」。
   网格是每个音节的起止位置（含 0 与末尾），组句直接在网格上做 DP：
   一条边覆盖 k 个音节，就要求词的字数也正好是 k。
   没有这条约束，「我要西安」和「我要先」会用同一串字母互相打架。 */
static bool BuildSyllableGrid(const std::string& input, std::string* out,
                              std::vector<int>* grid) {
    out->clear();
    grid->clear();
    grid->push_back(0);
    std::vector<std::string> units;
    if (!SplitUnits(input, units)) {
        grid->clear();
        return false;
    }
    for (const auto& u : units) {
        out->append(u);
        grid->push_back((int)out->size());
    }
    return true;
}

/* 一串拼音最多能切成几个音节。' 是硬边界，按段独立算最大切分。
   这里故意不套"整串是合法音节就不许再拆"那条规则——那条管的是出词，
   这条要的是"物理上装不装得下"，两件事。返回 -1 表示切不开
   （用户打了一半的音节，如 fenghl 末尾的 hl）。 */
static int MaxSyllableCount(const std::string& py) {
    int total = 0;
    size_t start = 0;
    for (;;) {
        const size_t end = py.find('\'', start);
        const size_t stop = (end == std::string::npos) ? py.size() : end;
        const size_t seg_len = stop - start;
        if (seg_len > 0) {
            std::vector<int> dp(seg_len + 1, -1);
            dp[0] = 0;
            for (size_t i = 0; i < seg_len; ++i) {
                if (dp[i] < 0) continue;
                for (size_t len = 1; len <= 6 && i + len <= seg_len; ++len) {
                    if (!SyllableIndex::IsSyllable(py, start + i, len)) continue;
                    if (dp[i + len] < dp[i] + 1) dp[i + len] = dp[i] + 1;
                }
            }
            if (dp[seg_len] < 0) return -1;
            total += dp[seg_len];
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return total;
}

/* 共用的字数计算：返回 false 表示词里有 ASCII 字符（英文/数字），不校验 */
static bool CjkCharCount(const std::string& word, int* chars) {
    *chars = 0;
    for (unsigned char c : word) {
        if (c < 0x80) return false;
        if ((c & 0xC0) != 0x80) ++*chars;
    }
    return true;
}

/* 查询端：键必须能完整切成音节，且音节数装得下词的字数。
   切不开的键是"打一半就选词"留下的截断键（zenm、eng），存了也复现不了。 */
bool WordFitsPinyinQuery(const std::string& py, const std::string& word) {
    int chars = 0;
    if (!CjkCharCount(word, &chars)) return true;
    /* 单字条目的键必须是完整性音节：一个字的拼音只有一个音节。
       老版本/误选会把「bj → 兵」这种跨键位的垃圾写进用户库，
       放行的话 bj 的整词路径会把「兵」当成吃掉 2 个字母的整词顶到第一，
       压过真正的 北京。 */
    if (chars <= 1) return IsWholeSyllable(py);
    const int syl = MaxSyllableCount(py);
    if (syl < 0) return false;
    return chars <= syl;
}

/* 学词端：同一套规则，但"切不开"不再否决——简拼 nh、混拼 fenghl 的键
   本来就不是完整拼音序列，这是刻意的缩写，学了才有置顶效果。 */
bool WordFitsPinyinLearn(const std::string& py, const std::string& word) {
    int chars = 0;
    if (!CjkCharCount(word, &chars)) return true;
    /* 单字只能按自己的完整拼音学（bing → 兵）；bj 这类缩写键不是兵的拼音，
       学进去只会变成整词置顶的垃圾条目。多字词的缩写键不受这条限制。 */
    if (chars <= 1) return IsWholeSyllable(py);
    const int syl = MaxSyllableCount(py);
    if (syl < 0) return py.size() >= (size_t)chars;   /* 缩写键至少要有这么多字母 */
    return chars <= syl;
}

/* 组句调试开关：设 DAPENG_SENT_DEBUG=1 打印每条边与汇总，调打分参数时用 */
bool g_sent_debug = std::getenv("DAPENG_SENT_DEBUG") != nullptr;

/* 只查词典（不含用户词库）的 log10 词频，查不到返回 -1。
   为什么需要它：用户词库里每条词的权重被换成 100000+log(次数)，那是"排序用
   的置顶常数"，原始词频被覆盖掉了。组句要按词频打分，就必须回词典拿原值——
   否则凡是学过的单字（用户打字多了，常用字全被学一遍）都会变成同一个分数，
   「是/时」「几/机」的差别消失，整句反而比不学还差（实测 86% → 67%）。 */
float DictLogFreq(ImeEngine* eng, const std::string& key, const std::string& word) {
    uint64_t value = 0;
    if (!eng->fst.exact(key, &value)) return -1.0f;
    float best = -1.0f;
    eng->cand.for_each(value, [&](const char* w, uint16_t len, float wt) {
        if (word.size() == (size_t)len &&
            std::memcmp(w, word.data(), (size_t)len) == 0 && wt > best) {
            best = wt;
        }
    });
    return best < 0 ? -1.0f : best / 100.0f;
}

/* 组句核心：纯小写拼音串 → 最多 max_paths 条候选句（按分数降序、已去重）。
   整串必须能被完整解码；解不全（还在打字/打错）返回 false，交给 phrase。
   抽成独立函数是为了让 ime_learn 在整句上屏时能按同一套切分逐词记 bigram，
   否则学到的只有"整句"这一个单位，上下文永远学不出来。

   句尾纠错探针（一批只换最后一个音节的变体）也复用同一套 DP 与收尾逻辑：
   SentDP 先跑固定前缀 [0,S-1) 的转移，再对每个变体只补进入 S 的几条边，
   结果与逐条调用 DecodeSentenceProbe 等价，但省掉十余倍的整串重复 DP。 */
struct SentBeamParams {
    int   top_w;
    int   states;
    int   per_word;
    float alt_margin;
};

static SentBeamParams GetSentBeamParams() {
    SentBeamParams p;
    p.top_w = SentEnvInt("DAPENG_SENT_TOPW", kSentTopW);
    p.states = SentEnvInt("DAPENG_SENT_STATES", kSentStates);
    p.per_word = SentEnvInt("DAPENG_SENT_PERWORD", kSentPerWord);
    p.alt_margin = SentEnvFloat("DAPENG_SENT_MARGIN", kSentAltMargin);
    /* 防止环境变量填错把引擎拖死/越界：上限与 buf[64]、K-best 规模对齐。 */
    if (p.top_w < 1) p.top_w = 1;
    if (p.top_w > 64) p.top_w = 64;
    if (p.states < 1) p.states = 1;
    if (p.states > 1000) p.states = 1000;
    if (p.per_word < 1) p.per_word = 1;
    if (p.per_word > 64) p.per_word = 64;
    if (!(p.alt_margin >= 0.0f)) p.alt_margin = 0.0f;
    if (p.alt_margin > 20.0f) p.alt_margin = 20.0f;
    return p;
}

/* 辅助探针档：句尾纠错（最多 12 个变体）和 typo 纠错深搜（最多 32/64 个
   变体）只需要 top-1/top-2 的兜底候选，且结果永远排在主整句之后；这些
   调用会成批重复解码，用 P4 放宽档（48/64/6）会把耗时放大十余倍。探针
   档退回旧的 24/20/3/1.80，主整句统一查询仍走 GetSentBeamParams() 的 P4
   放宽档，不牺牲展示排序质量。 */
const int   kProbeTopW     = 24;
const int   kProbeStates   = 20;
const int   kProbePerWord  = 3;
const float kProbeAltMargin = 1.80f;

static SentBeamParams GetProbeBeamParams() {
    SentBeamParams p;
    p.top_w = kProbeTopW;
    p.states = kProbeStates;
    p.per_word = kProbePerWord;
    p.alt_margin = kProbeAltMargin;
    return p;
}

/* 一个音节格能否拆成两个合法音节（xian→xi|an、qie→qi|e），用于把精确
   查询结果里的 2 字词挂进 k==1 的边（备选切分）。 */
static bool CalcAltUnit(const std::string& s, int i, int len) {
    if (!SyllableIndex::IsSyllable(s, (size_t)i, (size_t)len)) return false;
    for (int p = 1; p < len; ++p) {
        if (SyllableIndex::IsSyllable(s, (size_t)i, (size_t)p) &&
            SyllableIndex::IsSyllable(s, (size_t)(i + p), (size_t)(len - p))) {
            return true;
        }
    }
    return false;
}

struct SentDP {
    ImeEngine* eng = nullptr;
    std::vector<int> grid;
    int S = 0;
    SentBeamParams p{};
    std::vector<std::string> pool_word;
    std::vector<float> pool_dict;
    std::vector<std::vector<SentState>> dp;
    /* ContextBonus(前驱词, 当前词) 按 (前驱词id, 当前词id) 记忆化：
       PairContextOf 要做字符串拼接 + 哈希查找，是热点；同一对词在整轮
       DP 里大量重复（同词多前驱、同前驱多词位），结果只取决于两个词。 */
    std::unordered_map<uint64_t, float> ctx_cache;
    std::vector<std::pair<float, int>> tops;

    void Init(ImeEngine* e, std::vector<int> g, const SentBeamParams& prm) {
        eng = e;
        grid = std::move(g);
        S = (int)grid.size() - 1;
        p = prm;
        dp.resize((size_t)S + 1);
        dp[0].push_back(SentState{0.0f, -1, -1, -1});
        pool_word.reserve(256);
        pool_dict.reserve(256);
        ctx_cache.reserve(1024);
        tops.reserve((size_t)p.states + 8);
    }

    float CtxCached(int prev_wid, int cur_wid) {
        const uint64_t key = ((uint64_t)(uint32_t)prev_wid << 32) | (uint32_t)cur_wid;
        auto it = ctx_cache.find(key);
        if (it != ctx_cache.end()) return it->second;
        const float v = ContextBonus(eng, pool_word[prev_wid], pool_word[cur_wid]);
        ctx_cache.emplace(key, v);
        return v;
    }

    /* 保留该位置前 p.states 条状态。原实现每推入一个词就 partial_sort
       一次；DP 放宽后同一位置会被几十条边反复推入，排序成了热点。改成
       消费该位置前再裁一次，保留的状态集合不变。 */
    void Trim(int pos) {
        auto& vec = dp[(size_t)pos];
        if ((int)vec.size() <= p.states) return;
        std::partial_sort(vec.begin(), vec.begin() + p.states, vec.end(),
                          [](const SentState& a, const SentState& b) {
                              return a.score > b.score;
                          });
        vec.resize((size_t)p.states);
    }

    /* 处理一条边 (g, g+k)：查 key 下的精确候选，按词频/单字罚/上下文
       搭配给每个词打分，并把前 p.per_word 条前驱推入 dp[g+k]。 */
    void ProcessEdge(int g, int k, const std::string& key, bool alt_edge) {
        const int chars = k;
        ImeCandidate buf[64];
        const int n = ime_query(eng, key.c_str(), IME_QUERY_EXACT, 0, 64, buf);
        if (n <= 0) return;

        int added = 0;
        int alt_added = 0;
        const int i = grid[(size_t)g];
        const int j = grid[(size_t)(g + k)];
        for (int t = 0; t < n; ++t) {
            const int wchars = Utf8CharCount(buf[t].word);
            bool alt_word = false;
            if (wchars != chars) {
                /* 仅备选切分边（k==1 的可拆整音节）收键下的精确 2 字词 */
                int cjk = 0;
                if (!(alt_edge && wchars == 2 &&
                      CjkCharCount(buf[t].word, &cjk) && cjk == 2)) continue;
                alt_word = true;
            }
            if (alt_word) {
                if (alt_added >= p.top_w) continue;
            } else if (added >= p.top_w) {
                continue;
            }
            const int wlen = alt_word ? 2 : chars;   /* 实际词字数 */

            float w = buf[t].weight;
            /* 字典词的权重是 10000 + log10(词频)*100（所以普遍 >10000）；
               用户词额外带 +100000 的置顶常数。判"学过"必须用 50000 这条线，
               用 10000 会把整本字典都当成用户词。 */
            const bool learned = w > 50000.0f;
            float wl;
            if (learned) {
                /* 用户词的 100000+ 是排序常数，不是词频，当词频用会变成 900 分，
                   "今天帮你做点什么"会输给"今天帮你做的按什么"（的/按 都被学过）。
                   所以回词典取原始词频，取不到（纯自造词）才给中性值。 */
                float dw = DictLogFreq(eng, key, buf[t].word);
                if (dw < 0) dw = (wlen >= 2) ? 4.30f : 4.00f;
                else dw += 0.20f;      /* 学过 = 用户常用，给一点点加成 */
                wl = dw;
            } else {
                if (w > 10000.0f) w -= 10000.0f;   /* 去掉精确命中的置顶常数 */
                wl = w / 100.0f;                   /* log10(freq) */
            }
            /* 记下"纯词典"词频（还没混 unigram），给上层翻盘守卫用。 */
            const float dict_wl = wl;
            /* 语料 unigram 与词典词频量纲不同，取 20% 语料 + 80% 词典的折中。 */
            float uni_freq = -1.0f;
            if (eng->word_uni.lookup_word(buf[t].word, &uni_freq)) {
                wl = 0.80f * wl + 0.20f * uni_freq;
            }
            if (wl > 6.00f) wl = 6.00f;           /* 字典最高频词约 5.5，再高是异常值 */
            float uni = wl - kSentSegCost + kSentLenBonus * (wlen - 1);
            if (wlen == 1) {
                uni -= kSentSinglePen;
                if (IsCliticChar(buf[t].word)) uni -= kSentCliticPen;
            } else {
                /* 可信词频门槛按字数分档：词越长，词频天然越低。 */
                float gate = wlen == 2 ? kSentLowFreq
                           : (wlen == 3 ? kSentLowFreq - 0.5f
                                        : kSentLowFreq - 0.9f);
                if (wl < gate) uni -= (gate - wl) * kSentLowPen;
            }

            pool_word.push_back(buf[t].word);
            pool_dict.push_back(dict_wl);
            const int wid = (int)pool_word.size() - 1;
            if (g_sent_debug) {
                std::fprintf(stderr, "  edge [%d,%d) %-10s w=%.2f chars=%d uni=%.2f\n",
                             i, j, buf[t].word, (double)w, wlen, (double)uni);
            }

            /* 前驱取前 p.per_word 条，而不是只取最优的那一条。
               只留最优前驱，K-best 就只能"换最后一个词"：zheshiwodezeren
               的「这是我的责任」和「这时我的责任」结尾都是「责任」，
               选最优前驱后只留下「这时」，另一条被无声删掉。 */
            tops.clear();
            const auto& src = dp[(size_t)g];
            for (int ps = 0; ps < (int)src.size(); ++ps) {
                float sc = src[ps].score + uni;
                if (src[ps].word_id >= 0) {
                    sc += CtxCached(src[ps].word_id, wid);
                }
                tops.push_back(std::make_pair(sc, ps));
            }
            const size_t take = std::min(tops.size(), (size_t)p.per_word);
            std::partial_sort(tops.begin(), tops.begin() + take, tops.end(),
                              [](const std::pair<float, int>& a,
                                 const std::pair<float, int>& b) {
                                  return a.first > b.first;
                              });

            std::vector<SentState>& vec = dp[(size_t)(g + k)];
            for (size_t u = 0; u < take; ++u) {
                vec.push_back(SentState{tops[u].first, wid, g, tops[u].second});
            }
            if (alt_word) ++alt_added; else ++added;
        }
    }

    /* 从 dp[S] 回溯去重、上下文重排、按 margin 截断，输出前 max_paths 条。 */
    bool Extract(int max_paths, std::vector<DecodedSentence>* out) {
        if (dp[(size_t)S].empty()) return false;

        /* 同一个句子可能有多种切分（做点什么 = 整词，也可以 做|点|什么），
           文本相同就该只留一条，而且要留**分数最高**的那条。 */
        std::unordered_map<std::string, size_t> seen;
        std::vector<DecodedSentence> cands;
        for (int e = 0; e < (int)dp[(size_t)S].size(); ++e) {
            std::vector<int> path;
            int pos = S, idx = e;
            while (pos > 0 && idx >= 0) {
                const SentState& st = dp[(size_t)pos][(size_t)idx];
                if (st.word_id < 0) break;
                path.push_back(st.word_id);
                pos = st.from;
                idx = st.prev_state;
                if ((int)path.size() > 64) break;
            }
            if (pos != 0) continue;
            std::reverse(path.begin(), path.end());
            if (path.size() < 2) continue;   /* 单词句：phrase 已经排第一，不重复 */

            DecodedSentence d;
            d.score = dp[(size_t)S][(size_t)e].score;
            /* 句末语气词加分：只影响最终排序，不参与 Viterbi，
               否则会把前面所有路径的分数基准都带偏 */
            if (!path.empty()) {
                const std::string& last = pool_word[(size_t)path.back()];
                if (Utf8CharCount(last) == 1 && IsTailParticle(last)) {
                    d.score += kSentTailBonus;
                }
            }
            std::string joined;
            for (int wid : path) {
                d.words.push_back(pool_word[(size_t)wid]);
                d.dict += pool_dict[(size_t)wid];
                joined += pool_word[(size_t)wid];
            }
            auto it = seen.find(joined);
            if (it != seen.end()) {
                if (d.score > cands[it->second].score) cands[it->second] = d;
                continue;
            }
            if (g_sent_debug) {
                std::fprintf(stderr, "  path score=%.2f :", (double)d.score);
                for (const auto& w : d.words) std::fprintf(stderr, " %s", w.c_str());
                std::fprintf(stderr, "\n");
            }
            seen.emplace(joined, cands.size());
            cands.push_back(d);
        }
        if (cands.empty()) return false;

        /* n-best 重排：Viterbi 已经用带封顶的二元搭配挑过路径，这里对最终
           几条完整句子再复核一遍（未封顶搭配 + 三元搭配）。 */
        for (auto& d : cands) {
            const float ctx = SentenceContextScore(eng, d.words);
            if (g_sent_debug && ctx > 0.0f) {
                std::fprintf(stderr, "  rerank +%.2f -> %.2f :", (double)ctx,
                             (double)(d.score + ctx));
                for (const auto& w : d.words) std::fprintf(stderr, " %s", w.c_str());
                std::fprintf(stderr, "\n");
            }
            d.score += ctx;
        }

        std::sort(cands.begin(), cands.end(),
                  [](const DecodedSentence& a, const DecodedSentence& b) {
                      return a.score > b.score;
                  });
        /* 丢掉明显更差的断句：留着只会让候选窗里塞满病句，用户还得一条条看 */
        if (!cands.empty()) {
            size_t keep = 1;
            while (keep < cands.size() &&
                   cands[0].score - cands[keep].score <= p.alt_margin) {
                ++keep;
            }
            cands.resize(keep);
        }
        if (max_paths > 0 && (int)cands.size() > max_paths) cands.resize((size_t)max_paths);
        out->swap(cands);
        return true;
    }
};

/* 跑整串 DP：g=0..S-1，所有边 g+k<=S。 */
static void RunFullDP(SentDP* d, const std::string& s,
                      const std::vector<char>& alt_unit) {
    for (int g = 0; g < d->S; ++g) {
        d->Trim(g);
        if (d->dp[(size_t)g].empty()) continue;
        const int i = d->grid[(size_t)g];
        /* 从第 g 个音节往后取 k 个音节做一条边，词的字数必须等于 k
           （备选切分的 2 字词例外：1 个音节格挂 2 字词，见 ProcessEdge） */
        for (int k = 1; g + k <= d->S && k <= kSentMaxChars; ++k) {
            const int j = d->grid[(size_t)(g + k)];
            if (j - i > kSentSpanMax) break;
            const bool alt_edge = k == 1 && alt_unit[(size_t)g] != 0;
            const std::string key = s.substr((size_t)i, (size_t)(j - i));
            d->ProcessEdge(g, k, key, alt_edge);
        }
    }
    d->Trim(d->S);
}

bool DecodeSentence(ImeEngine* eng, const std::string& input, int max_paths,
                    std::vector<DecodedSentence>* out) {
    /* 先切音节网格：' 是用户写的硬边界，其余按最长匹配。
       网格定死之后，一条边覆盖几个音节就是几个字——「xian」只能是「先」，
       要「西安」得打「xi'an」。 */
    std::string s;
    std::vector<int> grid;
    if (!BuildSyllableGrid(input, &s, &grid)) return false;

    const int L = (int)s.size();
    /* 上限放宽到 64 字母（约 20~30 字整句）。DP 每位置只留 kSentStates
       条状态、每条边最多 kSentSpanMax 字母，长句仍是线性量级；真正的
       风险是错一个字母整句全崩，交给候选窗里的短句/词组兜底。 */
    if (L < 4 || L > 64) return false;
    const int S = (int)grid.size() - 1;  /* 音节数 */
    if (S <= 0) return false;

    SentDP d;
    d.Init(eng, grid, GetSentBeamParams());

    /* xian/xi'an 备选切分：合法整音节 u 若可拆成两个合法音节 u1+u2
       （xian→xi|an、qie→qi|e…），且词典在键 u 下有精确 2 字词（西安/西岸、
       企鹅），就把这些 2 字词直接挂进当前位置的单词 DP——它吃 1 个音节格、
       按 2 字词计长度分。以前在外层「插 ' 重跑整轮 DecodeSentence」每个可拆
       音节都要重跑一遍整句 DP，延迟线性翻倍；这里零额外查询：k==1 那条边的
       精确查询结果里本来就混着这些 2 字词，只是过去被「词字数必须等于音节数」
       过滤掉了。用户手打的 ' 仍按原样尊重：SplitUnits 已把 ' 当硬边界切音节格。 */
    std::vector<char> alt_unit((size_t)S, 0);
    for (int g = 0; g < S; ++g) {
        alt_unit[(size_t)g] = CalcAltUnit(s, d.grid[(size_t)g],
                                         d.grid[(size_t)(g + 1)] -
                                             d.grid[(size_t)g]);
    }
    RunFullDP(&d, s, alt_unit);
    return d.Extract(max_paths, out);
}

/* 辅助探针档整句解码：与 DecodeSentence 同一套 DP/收尾，只把 beam 收到
   探针档（见 GetProbeBeamParams 注释）。仅供句尾纠错/typo 纠错深搜这类
   成批重复解码的兜底候选使用。 */
bool DecodeSentenceProbe(ImeEngine* eng, const std::string& input, int max_paths,
                         std::vector<DecodedSentence>* out) {
    std::string s;
    std::vector<int> grid;
    if (!BuildSyllableGrid(input, &s, &grid)) return false;
    const int L = (int)s.size();
    if (L < 4 || L > 64) return false;
    const int S = (int)grid.size() - 1;
    if (S <= 0) return false;

    SentDP d;
    d.Init(eng, grid, GetProbeBeamParams());
    std::vector<char> alt_unit((size_t)S, 0);
    for (int g = 0; g < S; ++g) {
        alt_unit[(size_t)g] = CalcAltUnit(s, d.grid[(size_t)g],
                                         d.grid[(size_t)(g + 1)] -
                                             d.grid[(size_t)g]);
    }
    RunFullDP(&d, s, alt_unit);
    return d.Extract(max_paths, out);
}

/* 句尾纠错探针的批处理入口：prefix 是固定前缀（前 S-1 个音节拼成的串），
   tails 是一组候选末音节。对每个 prefix+tails[i] 返回与
   DecodeSentenceProbe(input, 1) 等价的 top-1 整句（解码失败为空）。 */
void DecodeSentenceTailVariants(ImeEngine* eng, const std::string& prefix,
                                const std::vector<std::string>& tails,
                                std::vector<std::vector<DecodedSentence>>* out) {
    out->assign(tails.size(), std::vector<DecodedSentence>());
    if (tails.empty()) return;

    std::string sp;
    std::vector<int> pgrid;
    std::vector<int> base_grid;
    bool have_base = false;
    auto shared_grid_of = [&](const std::string& tail, std::string* vs,
                             std::vector<int>* vgrid) -> bool {
        if (!BuildSyllableGrid(prefix + tail, vs, vgrid)) return false;
        if (*vs != prefix + tail) return false;
        const size_t Sp = sp.size();
        if (vgrid->size() != pgrid.size() + 1) return false;
        if (!std::equal(pgrid.begin(), pgrid.end(), vgrid->begin())) return false;
        if ((size_t)(*vgrid)[pgrid.size()] != vs->size()) return false;
        (void)Sp;
        return true;
    };
    if (BuildSyllableGrid(prefix, &sp, &pgrid) && pgrid.size() >= 2) {
        for (const auto& tail : tails) {
            std::string vs;
            std::vector<int> vgrid;
            if (!shared_grid_of(tail, &vs, &vgrid)) continue;
            if ((int)vs.size() < 4 || (int)vs.size() > 64) continue;
            base_grid = vgrid;
            have_base = true;
            break;
        }
    }
    if (!have_base) {
        for (size_t t = 0; t < tails.size(); ++t) {
            DecodeSentenceProbe(eng, prefix + tails[t], 1, &(*out)[t]);
        }
        return;
    }

    const int Sp = (int)pgrid.size() - 1;   /* 前缀音节数 */
    const int S = Sp + 1;                   /* 完整句音节数 */
    SentDP d;
    d.Init(eng, base_grid, GetProbeBeamParams());
    std::vector<char> pref_alt((size_t)Sp, 0);
    for (int g = 0; g < Sp; ++g) {
        pref_alt[(size_t)g] = CalcAltUnit(sp, pgrid[(size_t)g],
                                         pgrid[(size_t)(g + 1)] -
                                             pgrid[(size_t)g]);
    }
    /* 固定前缀的 DP 只跑一次（与 RunFullDP 相同，但不跨进末音节） */
    for (int g = 0; g < Sp; ++g) {
        d.Trim(g);
        if (d.dp[(size_t)g].empty()) continue;
        const int i = d.grid[(size_t)g];
        for (int k = 1; g + k <= Sp && k <= kSentMaxChars; ++k) {
            const int j = d.grid[(size_t)(g + k)];
            if (j - i > kSentSpanMax) break;
            const bool alt_edge = k == 1 && pref_alt[(size_t)g] != 0;
            const std::string key = sp.substr((size_t)i, (size_t)(j - i));
            d.ProcessEdge(g, k, key, alt_edge);
        }
    }
    d.Trim(Sp);

    for (size_t t = 0; t < tails.size(); ++t) {
        std::string vs;
        std::vector<int> vgrid;
        if (!shared_grid_of(tails[t], &vs, &vgrid) ||
            vgrid != base_grid || (int)vs.size() < 4 || (int)vs.size() > 64) {
            DecodeSentenceProbe(eng, prefix + tails[t], 1, &(*out)[t]);
            continue;
        }
        d.dp[(size_t)S].clear();
        const int j = d.grid[(size_t)S];
        const int i_tail = d.grid[(size_t)Sp];
        const bool last_alt = CalcAltUnit(vs, i_tail, j - i_tail);
        /* 前缀状态 dp[0..Sp] 已定；每个变体只补所有进入 S 的边 (g,S) */
        for (int g = 0; g <= Sp; ++g) {
            const int k = S - g;
            if (k > kSentMaxChars) continue;
            if (j - d.grid[(size_t)g] > kSentSpanMax) continue;
            if (d.dp[(size_t)g].empty()) continue;
            const std::string key = vs.substr((size_t)d.grid[(size_t)g],
                                              (size_t)(j - d.grid[(size_t)g]));
            const bool alt_edge = k == 1 && last_alt;
            d.ProcessEdge(g, k, key, alt_edge);
        }
        d.Trim(S);
        d.Extract(1, &(*out)[t]);
    }
}

/* ============ 声母整句：首字母词格 + beam 搜索 ============ */

const int   kInitMaxSpan   = 24;    /* 一段最多覆盖 24 个字母（输入上限） */
const float kInitWholeScore = 100.0f; /* 整串恰好等于一个词：最全匹配固定最高分 */
const float kInitSinglePen  = 2.0f; /* 声母整句里的单字惩罚：7 个高频单字不能加过 7 字词 */
const int   kInitBeam      = 64;    /* 每个字母位置最多保留多少条状态 */
const int   kInitTopWords  = 8;     /* 每条边最多取几个候选词 */
const float kInitRecentBonus = 0.35f; /* 最近上屏词加分（与全拼排序一致） */
/* 全拼精确匹配（mianqiang → 勉强）的每字母加分：用户明明把音节打全了，
   就该优先按整词/整段理解，而不是拆成两个声母简拼去凑句子。
   0.90/字母：mianqiangnengyongl 的 勉强+能用(17 字母全拼) 能压过
   女儿+能够+用来 这种"声母简写凑出来的病句"。 */
const float kInitExactBonus = 1.10f;
/* 混打前缀（zenm → 怎么办，zen 是全拼、m/b 是声母）的每字母加分。
   比全拼整词低：用户把整段打全（能用）比只打了前半段（用来）更可信。 */
const float kInitMixBonus = 0.45f;
/* 音节级模糊（mi ≈ mo → 模糊）每个按键距离单位的惩罚。首音节打错一个相邻键
   时，仍按"用户打了这个音节"给混打覆盖加分，但用这个惩罚跟精确匹配拉开，
   并让键盘上更近的候选占优。 */
const float kInitTypoPen = 0.30f;

struct InitEdge {
    std::string word;
    float       weight;
    int         chars;
    /* 全拼覆盖：exact_len = 整段就是这个词的完整拼音（mianqiang → 勉强）；
       mix_len = 混打前缀覆盖的字母数（zenmb → 怎么办，zen 是全拼）；
       纯声母简写两者都为 0。得分按覆盖字母数加分，与具体是哪个词无关。 */
    int         exact_len;
    int         mix_len;
    /* 音节级模糊（mi ≈ mo → 模糊）的按键代价惩罚，<=0；
       同一词既精确又模糊命中时取惩罚最小的那条。 */
    float       typo_pen;
};

struct InitState {
    float       score;
    std::string word;    /* 该状态最后一个词，用于上下文加分回溯 */
    int         from;    /* 起点字母位置 */
    int         parent;  /* 前驱在 dp[from] 中的下标 */
};

void ConsiderInitWord(std::unordered_map<std::string, InitEdge>* merged,
                      const std::string& word, float weight, int chars,
                      int exact_len = 0, int mix_len = 0,
                      float typo_pen = 0.0f) {
    if (chars <= 0) return;
    auto it = merged->find(word);
    if (it == merged->end()) {
        (*merged)[word] = InitEdge{word, weight, chars, exact_len, mix_len,
                                   typo_pen};
        return;
    }
    /* 同一个词可能既是纯声母边又是全拼边：覆盖数取大的 */
    if (exact_len > it->second.exact_len) it->second.exact_len = exact_len;
    if (mix_len > it->second.mix_len) it->second.mix_len = mix_len;
    if (typo_pen > it->second.typo_pen) it->second.typo_pen = typo_pen;
    if (weight > it->second.weight) it->second.weight = weight;
}

/* 混打的一般形式：一个词里每个音节，用户可以打全拼，也可以只打首字母。
     yhou    = y|hou          → 以后
     zmeban  = z|me|ban       → 怎么办
     zenmban = zen|m|ban      → 怎么办
   不针对具体"规则"写死：对输入串做 1 字母声母 / 完整音节 的切分搜索，
   折成声母键查 abbrev 索引，再用候选自带的完整拼音逐音节校验。
   DFS 有节点数和键数上限，不会指数爆炸（真实输入的可切分点很少）。 */
const int kMixKeyCap = 64;    /* 每段最多试多少个声母键 */
const int kMixNodeCap = 8192; /* 每段搜索节点上限 */

/* 混打 token：声母（c / sh / zh / ch）或完整音节（shi / zhong） */
struct MixTok {
    std::string text;
    bool        full;   /* true = 完整音节；false = 声母（1~2 字母） */
};

/* 词拼音能否和 token 序列逐音节对齐：
   声母 token 只要是某个音节的开头即可（sh → shi / shan），
   完整音节 token 必须与音节完全相等。
   用带记忆的搜索，不做全部分解的枚举（长拼音的切分数量会超上限）。 */
static bool MatchSyllablePattern(const std::string& py,
                                 const std::vector<MixTok>& tok,
                                 size_t ti, size_t pi,
                                 std::vector<int8_t>* memo) {
    if (ti == tok.size()) return pi == py.size();
    int8_t& m = (*memo)[ti * (py.size() + 1) + pi];
    if (m != -1) return m != 0;
    bool ok = false;
    const MixTok& t = tok[ti];
    if (!t.full) {
        if (py.compare(pi, t.text.size(), t.text) == 0) {
            for (int len = (int)t.text.size();
                 len <= 6 && pi + (size_t)len <= py.size(); ++len) {
                if (!SyllableIndex::IsSyllable(py, (int)pi, len)) continue;
                if (MatchSyllablePattern(py, tok, ti + 1, pi + (size_t)len,
                                         memo)) {
                    ok = true;
                    break;
                }
            }
        }
    } else if (py.compare(pi, t.text.size(), t.text) == 0) {
        ok = MatchSyllablePattern(py, tok, ti + 1, pi + t.text.size(), memo);
    }
    m = ok ? 1 : 0;
    return ok;
}

void CollectMixWordEdges(ImeEngine* eng, const std::string& s,
                         std::unordered_map<std::string, InitEdge>* merged) {
    struct St {
        size_t pos;
        std::string key;
        std::vector<MixTok> tok;
        int full;               /* 已按全拼打出的字母数 */
        std::string sig;        /* token 序列签名，用于去重 */
    };
    auto is_init = [](char c) {
        static const char* kInits = "bpmfdtnlgkhjqxrzcsyw";
        return std::strchr(kInits, c) != nullptr;
    };

    std::vector<St> stack;
    stack.push_back(St{0, std::string(), std::vector<MixTok>(), 0, std::string()});
    std::unordered_set<std::string> tried;
    int nodes = 0;
    int keys = 0;
    const size_t n = s.size();

    while (!stack.empty() && nodes < kMixNodeCap && keys < kMixKeyCap) {
        St st = std::move(stack.back());
        stack.pop_back();
        ++nodes;
        if (st.pos == n) {
            if (st.tok.size() < 2) continue;   /* 单字不算混打 */
            if (!tried.insert(st.sig).second) continue;
            ++keys;
            uint64_t off = 0;
            if (!eng->abbrev.find(st.key.c_str(), &off)) continue;
            eng->abbrev.for_each(off,
                [&](const char* w, uint16_t wlen, float wt,
                    const char* py, uint16_t pylen) {
                    if (!py || pylen == 0) return;
                    const std::string word(w, wlen);
                    const int chars = Utf8CharCount(word);
                    if (chars != (int)st.tok.size()) return;
                    const std::string py_str(py, pylen);
                    std::vector<int8_t> memo(
                        (st.tok.size() + 1) * (py_str.size() + 1), -1);
                    if (!MatchSyllablePattern(py_str, st.tok, 0, 0, &memo)) {
                        return;
                    }
                    ConsiderInitWord(merged, word, wt, chars, 0, st.full);
                });
            continue;
        }
        /* 这一位当声母：zh / ch / sh 是双字母声母，整段吃掉 */
        if (st.pos + 1 < n) {
            const char c0 = s[st.pos];
            const char c1 = s[st.pos + 1];
            const bool two = (c0 == 'z' && c1 == 'h') ||
                             (c0 == 'c' && c1 == 'h') ||
                             (c0 == 's' && c1 == 'h');
            if (two) {
                St nx = st;
                const std::string t = s.substr(st.pos, 2);
                nx.tok.push_back(MixTok{t, false});
                nx.key.push_back(t[0]);
                nx.sig += t;
                nx.sig.push_back('|');
                nx.pos = st.pos + 2;
                stack.push_back(std::move(nx));
            }
        }
        if (is_init(s[st.pos])) {
            St nx = st;
            const std::string t(1, s[st.pos]);
            nx.tok.push_back(MixTok{t, false});
            nx.key.push_back(t[0]);
            nx.sig += t;
            nx.sig.push_back('|');
            nx.pos = st.pos + 1;
            stack.push_back(std::move(nx));
        }
        /* 这一位起按完整音节：吃掉 2~6 个字母 */
        for (int len = 2; len <= 6; ++len) {
            if (st.pos + (size_t)len > n) break;
            if (!SyllableIndex::IsSyllable(s, st.pos, len)) continue;
            St nx = st;
            const std::string t = s.substr(st.pos, (size_t)len);
            nx.tok.push_back(MixTok{t, true});
            nx.key.push_back(t[0]);
            nx.sig += t;
            nx.sig.push_back('|');
            nx.full += len;
            nx.pos = st.pos + (size_t)len;
            stack.push_back(std::move(nx));
        }
    }
}

/* 收集"从 pos 起、跨 span 个字母"的全部候选词。
   两条来源：
   1) 纯声母：span 个字母直接查 abbrev.bin；span==1 查 initial.bin 单字表。
   2) 混打：见 CollectMixWordEdges（全拼/声母任意组合）。 */
void CollectInitEdges(ImeEngine* eng, const std::string& in, int pos, int span,
                      std::vector<InitEdge>* out) {
    std::unordered_map<std::string, InitEdge> merged;

    if (span >= 2) {
        int qcap = SentEnvInt("DAPENG_INIT_QUERY", 16);
        if (qcap < 1) qcap = 1;
        if (qcap > 256) qcap = 256;
        std::vector<ImeCandidate> buf((size_t)qcap);
        const int n =
            ime_query_abbrev(eng, in.substr(pos, span).c_str(), qcap, buf.data());
        for (int i = 0; i < n; ++i) {
            const int chars = Utf8CharCount(buf[i].word);
            /* 字数通常等于字母数；用户按整串输入的整句允许不等。
               但单字用户词不能当缩写用：全拼学词会存 "li → 里"，
               若放行就会让 lixg 解析成 里(li)+效果(xg) 这种荒唐切法。 */
            if (chars == span || (buf[i].is_user && chars >= 2)) {
                ConsiderInitWord(&merged, buf[i].word, buf[i].weight, chars);
            }
        }
    } else if (span == 1 && eng->initial.valid()) {
        eng->initial.for_each(in[pos], [&](const char* w, uint16_t len, float wt) {
            ConsiderInitWord(&merged, std::string(w, len), wt, 1);
        });
    }

    /* 段本身正好是一个词的全拼（mianqiang → 勉强）：整段作为一条词边。
       不限于句尾 —— "mianqiangnengyongl" 必须能解成 勉强|能用|了，
       不能因为 nengyong 在句子中间就把它拆成一个个字母。
       校验候选拼音与整段完全相等、字数=音节数，乱拼不会命中。 */
    if (span >= 2) {
        const std::string s = in.substr(pos, span);
        if (CanSplitAll(s)) {
            std::vector<std::vector<std::string>> cuts;
            {
                std::vector<std::string> cur;
                EnumSplits(s, 0, cur, &cuts, 8);
            }
            for (const auto& cut : cuts) {
                std::string key;
                key.reserve(cut.size());
                for (const auto& sy : cut) key.push_back(sy[0]);

                uint64_t off = 0;
                if (!eng->abbrev.find(key, &off)) continue;
                eng->abbrev.for_each(off,
                    [&](const char* w, uint16_t wlen, float wt,
                        const char* py, uint16_t pylen) {
                        if (!py || (int)pylen != span) return;
                        if (std::memcmp(py, s.data(), (size_t)span) != 0) return;
                        const std::string word(w, wlen);
                        if (Utf8CharCount(word) != (int)cut.size()) return;
                        ConsiderInitWord(&merged, word, wt, (int)cut.size(),
                                         span, 0);
                    });
            }
        }
    }

    /* 混打只在"这一段正好吃到输入末尾"时启用：句中间的混拼会凭空多出
       很多切法，而输入后半段本来就是声母，没人会在句子中间换成全拼。
       这里不做"规则穷举"，而是把全拼/声母的任意组合交给
       CollectMixWordEdges 做有上限的切分搜索，再用候选拼音逐音节校验：
         pingpq = ping + p + q → 乒乓球
         yhou   = y + hou      → 以后
         zenmban = zen + m + ban → 怎么办 */
    if (span >= 3 && pos + span == (int)in.size()) {
        CollectMixWordEdges(eng, in.substr(pos, span), &merged);
    }

    /* 反向混打（句中的词，句尾已由 CollectMixWordEdges 覆盖）：
       第一个音节只打声母、后面按全拼（yhou = y + hou → 以后）。
       只允许 1 个前缀声母：多位前缀会和"纯声母简拼"撞车
       （nhma 应该是 你好+敏感，不能被 你好吗 抢走）。
       校验：词拼音必须以 suffix 结尾；剩余部分能按音节切开，且首字母串
       正好等于用户打的前缀、总字数=音节数。 */
    if (span >= 3 && pos + span < (int)in.size()) {
        const std::string s = in.substr(pos, span);
        for (int pre = 1; pre <= 1; ++pre) {
            const std::string prefix = s.substr(0, (size_t)pre);
            const std::string suffix = s.substr((size_t)pre);
            if (!CanSplitAll(suffix)) continue;

            std::vector<std::vector<std::string>> suf_cuts;
            {
                std::vector<std::string> cur;
                EnumSplits(suffix, 0, cur, &suf_cuts, 8);
            }
            for (const auto& cut : suf_cuts) {
                std::string key = prefix;
                key.reserve((size_t)pre + cut.size());
                for (const auto& sy : cut) key.push_back(sy[0]);

                uint64_t off = 0;
                if (!eng->abbrev.find(key, &off)) continue;
                eng->abbrev.for_each(off,
                    [&](const char* w, uint16_t wlen, float wt,
                        const char* py, uint16_t pylen) {
                        if (!py || (int)pylen <= (int)suffix.size()) return;
                        const std::string py_str(py, pylen);
                        const size_t rest_len =
                            py_str.size() - suffix.size();
                        if (py_str.compare(rest_len, suffix.size(), suffix) != 0) {
                            return;
                        }
                        const std::string rest = py_str.substr(0, rest_len);
                        std::vector<std::vector<std::string>> rest_cuts;
                        {
                            std::vector<std::string> cur;
                            EnumSplits(rest, 0, cur, &rest_cuts, 8);
                        }
                        const std::string word(w, wlen);
                        for (const auto& rc : rest_cuts) {
                            if ((int)rc.size() != pre) continue;
                            std::string ini;
                            for (const auto& sy : rc) ini.push_back(sy[0]);
                            if (ini != prefix) continue;
                            if ((int)rc.size() + (int)cut.size() !=
                                Utf8CharCount(word)) continue;
                            /* 后缀这部分用户是按全拼打的，计入混打覆盖数 */
                            ConsiderInitWord(&merged, word, wt,
                                             Utf8CharCount(word), 0,
                                             (int)suffix.size());
                            break;
                        }
                    });
            }
        }
    }

    /* 音节级模糊混打：用户把某段开头的一个完整音节打错了一个相邻键，
       后面只打声母（mih = mi≈mo + h → 模糊；接 ss → 搜索）。
       只枚举"完整音节前缀 + 纯声母后缀"的形态，且前缀必须是相邻键变体，
       所以不会跟精确的全拼/简拼边重复，长全拼串（后缀含元音）也自然跳过。
       每个候选按按键距离记惩罚，排序时仍优先显示更贴近键入的读法。
       只在段尾之外启用：段尾的混打已由 CollectMixWordEdges 按原样精确处理
       （fenghl → 风火轮，不能被 feng≈fang 的 防护林 顶掉）。 */
    if (span >= 3 && pos + span < (int)in.size()) {
        const std::string s = in.substr(pos, span);
        for (int lp = 2; lp < span; ++lp) {
            const std::string p = s.substr(0, (size_t)lp);
            if (!IsWholeSyllable(p)) continue;
            const std::string suffix = s.substr((size_t)lp);
            bool suffix_ok = true;
            for (char c : suffix) {
                if (!std::strchr("bpmfdtnlgkhjqxrzcsyw", c)) {
                    suffix_ok = false;
                    break;
                }
            }
            if (!suffix_ok) continue;

            std::vector<std::pair<std::string, int>> alts;
            NeighborSyllables(p, alts);
            for (const auto& alt : alts) {
                const std::string& t = alt.first;
                /* 只改元音、不改声母：用户是把音节打错一个键（mi ≈ mo），
                   m 这个首字母仍然可信。若连声母都换（mi → ni 你好），
                   已经不是"缩写"而是另一个词的简拼，交给全拼纠正处理，
                   否则高频词会靠词频把真正的缩写候选挤掉。 */
                if (t[0] != p[0]) continue;
                std::string key(1, t[0]);
                key += suffix;
                uint64_t off = 0;
                if (!eng->abbrev.find(key, &off)) continue;
                eng->abbrev.for_each(off,
                    [&](const char* w, uint16_t wlen, float wt,
                        const char* py, uint16_t pylen) {
                        if (!py || (int)pylen <= (int)t.size()) return;
                        if (std::memcmp(py, t.data(), t.size()) != 0) return;
                        const std::string rest(py + t.size(),
                                               (size_t)pylen - t.size());
                        if (!CanSplitAll(rest)) return;
                        std::vector<std::vector<std::string>> cuts;
                        {
                            std::vector<std::string> cur;
                            EnumSplits(rest, 0, cur, &cuts, 8);
                        }
                        const std::string word(w, wlen);
                        const int chars = Utf8CharCount(word);
                        for (const auto& cut : cuts) {
                            if ((int)cut.size() != (int)suffix.size()) continue;
                            std::string ini;
                            for (const auto& sy : cut) ini.push_back(sy[0]);
                            if (ini != suffix) continue;
                            if (chars != 1 + (int)suffix.size()) break;
                            /* 用户把这一个音节完整打出来了（虽然按错一个键），
                               计入混打覆盖；再按按键距离扣分。 */
                            ConsiderInitWord(&merged, word, wt, chars, 0, lp,
                                             -(float)alt.second * kInitTypoPen);
                            break;
                        }
                    });
            }
        }
    }

    /* 每条边只留权重最高的若干个，控制 beam 规模 */
    std::vector<InitEdge> vec;
    vec.reserve(merged.size());
    for (auto& kv : merged) vec.push_back(kv.second);
    int kTop = SentEnvInt("DAPENG_INIT_TOPW", kInitTopWords);
    if (kTop < 1) kTop = 1;
    if (kTop > 256) kTop = 256;
    const size_t keep = std::min(vec.size(), (size_t)kTop);
    std::partial_sort(vec.begin(), vec.begin() + keep, vec.end(),
                      [](const InitEdge& a, const InitEdge& b) {
                          if (a.weight != b.weight) return a.weight > b.weight;
                          return a.word < b.word;
                      });
    vec.resize(keep);
    out->insert(out->end(), vec.begin(), vec.end());
}

/* 一条边的 unigram 分：词权还原成 log10 词频后套用与全拼整句同一套
   段成本 / 单字惩罚。abbrev.bin 里的权重是 100*log10(词频) 量级，
   直接取 log10 会被压成 2~3 的窄区间，导致"拆成更多词"永远占便宜
   （wsm 会被拆成 我是+没 而不是 为什么）。用户词权重是置顶常数，
   给一个固定的高词频值，靠上下文/最近用词体现个性。 */
float InitEdgeScore(const InitEdge& e) {
    float wl;
    if (e.weight > 50000.0f) {
        wl = 8.0f;                       /* 用户学过：压过任何词典组合 */
    } else {
        wl = e.weight / 100.0f;          /* 还原 log10(词频) */
        if (wl > 6.0f) wl = 6.0f;        /* 字典最高频词约 5.5，再高是异常值 */
    }
    float uni = wl - kSentSegCost + kSentLenBonus * (e.chars - 1);
    /* 全拼覆盖的加分：按"这段里用户打了几个完整拼音字母"算。
       整段全拼（能用）> 混打前缀（zen 之于 怎么办）> 纯声母。
       只给 2 字及以上词加分——单字全拼（mian → 面）本来就是逐字路径。 */
    if (e.chars >= 2) {
        uni += kInitExactBonus * (float)e.exact_len;
        uni += kInitMixBonus * (float)e.mix_len;
    }
    uni += e.typo_pen;
    if (e.chars == 1) {
        uni -= kInitSinglePen;
        if (IsCliticChar(e.word)) uni -= kSentCliticPen;
    } else {
        const float gate = e.chars == 2 ? kSentLowFreq
                         : (e.chars == 3 ? kSentLowFreq - 0.5f
                                         : kSentLowFreq - 0.9f);
        if (wl < gate) uni -= (gate - wl) * kSentLowPen;
    }
    return uni;
}

/* 声母串 → 最多 max_paths 条完整整句（按分数降序、已去重）。
   每个字母位置按 beam 宽保留状态，必须完整消耗输入。 */
bool DecodeInitials(ImeEngine* eng, const std::string& input, int max_paths,
                    std::vector<DecodedInitials>* out, bool whole_first) {
    const int n = (int)input.size();
    if (n < 2 || n > 24) return false;
    for (char c : input) {
        if (c < 'a' || c > 'z') return false;
    }

    /* 边只跟 (起点, 跨度) 有关，先算好，DP 时直接复用 */
    int kBeam = SentEnvInt("DAPENG_INIT_BEAM", kInitBeam);
    float kInitMargin = SentEnvFloat("DAPENG_INIT_MARGIN", kInitAltMargin);
    int kInitEnds = SentEnvInt("DAPENG_INIT_ENDS", 64);
    if (kBeam < 1) kBeam = 1;
    if (kBeam > 8192) kBeam = 8192;
    if (!(kInitMargin >= 0.0f)) kInitMargin = 0.0f;
    if (kInitMargin > 20.0f) kInitMargin = 20.0f;
    if (kInitEnds < 1) kInitEnds = 1;
    if (kInitEnds > 4096) kInitEnds = 4096;
    const bool init_dbg = std::getenv("DAPENG_INIT_DEBUG") != nullptr;
    std::vector<std::vector<std::vector<InitEdge>>> edges((size_t)n);
    for (int i = 0; i < n; ++i) {
        const int max_span = std::min(kInitMaxSpan, n - i);
        edges[i].resize((size_t)max_span + 1);
        for (int span = 1; span <= max_span; ++span) {
            CollectInitEdges(eng, input, i, span, &edges[i][span]);
            if (init_dbg && !edges[i][span].empty()) {
                std::fprintf(stderr, "IEDGE [%d,+%d) n=%zu:", i, span,
                             edges[i][span].size());
                for (size_t z = 0; z < edges[i][span].size() && z < 12; ++z) {
                    std::fprintf(stderr, " %s/e%.1f/t%.1f",
                        edges[i][span][z].word.c_str(),
                        (double)edges[i][span][z].exact_len,
                        (double)edges[i][span][z].weight);
                }
                std::fprintf(stderr, "\n");
            }
        }
    }

    std::vector<std::vector<InitState>> dp((size_t)n + 1);
    dp[0].push_back(InitState{0.0f, std::string(), -1, -1});

    for (int i = 0; i < n; ++i) {
        if (dp[i].empty()) continue;
        const int max_span = (int)edges[i].size() - 1;
        for (int span = 1; span <= max_span; ++span) {
            const std::vector<InitEdge>& es = edges[i][span];
            if (es.empty()) continue;
            const int j = i + span;
            std::vector<InitState>& next = dp[j];
            for (size_t si = 0; si < dp[i].size(); ++si) {
                const InitState& st = dp[i][si];
                for (const InitEdge& e : es) {
                    /* 整串恰好被这一个词吃完 = 最全匹配：直接给最高分，
                       同类（多个整词）之间再按词频排。这样无论用户词库、
                       上下文怎么加分，都不可能把「最全匹配」挤下去。 */
                    if (whole_first && i == 0 && span == n) {
                        /* 用户词分档：选过两次以上 7.0（钉死）、选过一次 6.5
                           （压过词典整词）、词典词/被降级的旧词按词频取到 6.0。
                           都取 6.0 的话 106 打 106，会落到字典序：
                           '带' 永远压 '打'（dbsc 的 带病上场 vs 打包上传）。 */
                        float wl;
                        if (e.weight >= 100000.0f) wl = 7.0f;
                        else if (e.weight >= 10000.0f) wl = 6.5f;
                        else wl = std::min(e.weight / 100.0f, 6.0f);
                        next.push_back(InitState{kInitWholeScore + wl, e.word, i, (int)si});
                        continue;
                    }
                    float sc = st.score + InitEdgeScore(e);
                    if (!st.word.empty()) {
                        sc += ContextBonus(eng, st.word, e.word);
                    }
                    for (const auto& r : eng->recent_words) {
                        if (r == e.word) { sc += kInitRecentBonus; break; }
                    }
                    next.push_back(InitState{sc, e.word, i, (int)si});
                }
            }
            if ((int)next.size() > kBeam) {
                std::partial_sort(next.begin(), next.begin() + kBeam,
                                  next.end(),
                                  [](const InitState& a, const InitState& b) {
                                      return a.score > b.score;
                                  });
                next.resize(kBeam);
            }
        }
    }

    if (dp[n].empty()) return false;

    std::vector<std::pair<float, int>> ends;
    ends.reserve(dp[n].size());
    for (int k = 0; k < (int)dp[n].size(); ++k) {
        ends.push_back(std::make_pair(dp[n][k].score, k));
    }
    std::sort(ends.begin(), ends.end(),
              [](const std::pair<float, int>& a, const std::pair<float, int>& b) {
                  return a.first > b.first;
              });
    if ((int)ends.size() > kInitEnds) ends.resize((size_t)kInitEnds);

    std::vector<DecodedInitials> cands;
    std::unordered_map<std::string, size_t> seen;
    for (const auto& ep : ends) {
        std::vector<std::string> rev;
        int pos = n, idx = ep.second;
        bool ok = true;
        while (pos > 0) {
            if (idx < 0 || idx >= (int)dp[pos].size()) { ok = false; break; }
            const InitState& st = dp[pos][idx];
            if (st.from < 0 || st.from >= pos) { ok = false; break; }
            rev.push_back(st.word);
            pos = st.from;
            idx = st.parent;
            if (rev.size() > 64) { ok = false; break; }
        }
        if (!ok || pos != 0 || rev.empty()) continue;
        std::reverse(rev.begin(), rev.end());

        std::string joined;
        for (const auto& w : rev) joined += w;
        if (Utf8CharCount(joined) < 2) continue;

        auto it = seen.find(joined);
        if (it != seen.end()) {
            if (ep.first > cands[it->second].score) {
                cands[it->second] = DecodedInitials{rev, ep.first};
            }
            continue;
        }
        seen.emplace(joined, cands.size());
        cands.push_back(DecodedInitials{rev, ep.first});
    }
    if (cands.empty()) return false;
    if (init_dbg) {
        std::fprintf(stderr, "IFINAL n=%zu:\n", cands.size());
        for (size_t z = 0; z < cands.size() && z < 10; ++z) {
            std::fprintf(stderr, "  %.2f:", (double)cands[z].score);
            for (const auto& w : cands[z].words) std::fprintf(stderr, " %s", w.c_str());
            std::fprintf(stderr, "\n");
        }
    }

    /* 声母整句同样过一遍 n-best 重排：声母串本身的歧义比全拼大得多
       （一个字只有一个字母），边级大二元搭配更不足以定句。 */
    for (auto& d : cands) {
        d.score += SentenceContextScore(eng, d.words);
    }

    std::sort(cands.begin(), cands.end(),
              [](const DecodedInitials& a, const DecodedInitials& b) {
                  return a.score > b.score;
              });
    /* 整串恰好是一个词（最全匹配）时，只留这类整词路径，不再给"拆成几段"
       的备选。rmjfj 本来有 人民解放军 这一条完整命中，解码器却又用
       人们 + 解放军 凑出个 人们解放军 排在后面 —— 词库里根本没有这个词，
       它只是两个词的临时拼接，放进候选窗只会让人以为词库脏了。
       多个整词（wm 的 我们 / 完美）仍然都留着，按词频排。 */
    if (whole_first && cands[0].words.size() == 1) {
        std::vector<DecodedInitials> whole;
        whole.reserve(cands.size());
        for (const auto& c : cands) {
            if (c.words.size() == 1) whole.push_back(c);
        }
        cands.swap(whole);
    }

    /* 整词路径都是词库里真实存在的词，不能按"整句拼得好不好"来裁：
       学过 打包上传 后 dbsc 首位分被抬到 106，带病上场(102)、东北酸菜(101)
       与它差 4~5 分，照搬下面的 margin 会把整批备选一起裁掉，用户会以为
       词库里的词被"冲掉"了。margin 只用来挡多词硬凑出来的病句。 */
    if (cands[0].words.size() == 1) {
        if (max_paths > 0 && (int)cands.size() > max_paths) cands.resize(max_paths);
        out->swap(cands);
        return true;
    }

    /* 明显更差的切法不给：候选窗里塞满硬凑的病句只会干扰选择。
       整词置顶后分数会拉开一大截，但至少保留 2 条备选，方便用户改选。 */
    size_t keep = 1;
    while (keep < cands.size() &&
           (keep < 2 || cands[0].score - cands[keep].score <= kInitMargin)) {
        ++keep;
    }
    cands.resize(keep);
    if (max_paths > 0 && (int)cands.size() > max_paths) cands.resize(max_paths);
    out->swap(cands);
    return true;
}

/* 把解码结果格式化成候选。整句至少 3 个字才算句子：wukai 会被解成
   「舞慨」这种两个字的东西，它一插到候选最前就把词组路径辛苦排好的
   「五开」挤到后面去了。两个字以内的输入，词组候选本来就够用。 */
int FormatSentenceCandidates(const std::vector<DecodedSentence>& cands,
                                    int letters, int max_results,
                                    ImeCandidate* out) {
    int n = 0;
    for (const auto& c : cands) {
        std::string joined;
        for (const auto& w : c.words) joined += w;
        if (joined.size() >= sizeof(out[0].word)) continue;
        if (Utf8CharCount(joined) < 3) continue;
        std::strncpy(out[n].word, joined.c_str(), sizeof(out[n].word) - 1);
        out[n].word[sizeof(out[n].word) - 1] = '\0';
        out[n].weight = c.score;
        out[n].is_user = 0;
        out[n].pinyin_len = letters;   /* 一次吃掉全部输入 */
        if (++n >= max_results) break;
    }
    return n;
}

}  // extern "C"

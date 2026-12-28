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
#include "ime_rerank.h"

extern "C" {

/* 用户词权重：输入是「时间衰减后的有效次数」（见 UserEffectiveCount），
 * 输出候选权重。三档设计，每档都落在下游还原词频逻辑不会误读的"安全权重段"：
 *
 *   eff <= 0      → 5000     降级档：被"改选"归零的旧词，排到任何真选过的词
 *                            之下，但仍留在词库可改选回来。
 *   0 < eff < 2   → 10200+   中频档：只选过 1 次，或时间衰减到不足 2 次有效。
 *                            一次手滑不置顶（防误学）；旧词久不用衰减到这里，
 *                            不再霸榜——这就是"时间衰减"的落点。
 *   eff >= 2      → 100000+  置顶档：确实常用（≥2 次且不久之前）。随有效次数
 *                            渐进上升：2 次→100000、3 次→~106600、5 次→~115800、
 *                            10 次→~125900，趋近 130000 上限，不再是一刀切常数。
 *
 * 为什么置顶档从 100000 起、不往下探：下游多处靠权重数值识别"用户词"——
 * DecodeSentence/InitEdgeScore 用 >50000 决定回词典取真实词频，T9 用
 * >=100000 决定权重原样保留，整词分档用 >=100000 给 7.0。1 万~5 万段会被
 * 误当成"超高频词"（还原出 wl=6 满分）。让用户词恒 >=100000 或 <=10200，
 * 这些识别点零改动；衰减词落到 10200 中频档同样安全。
 *
 * "渐进"体现在置顶档内（用得多→权重高，平滑饱和）；1 次→2 次的台阶是
 * 刻意的防手滑边界（一次误选不该置顶），与旧版语义一致。 */
const float kUserOnceWeight = 10200.0f;

float user_boost(float eff) {
    if (eff <= 0.0f) return 5000.0f;                          /* 降级档 */
    if (eff < 2.0f) return kUserOnceWeight + std::log(1.0f + eff);   /* 中频档 */
    /* 置顶档：100000 基线 + 30000 饱和增量；eff=2→0、10→~25900、上限 ~130000 */
    return 100000.0f + 30000.0f * (1.0f - std::exp(-0.25f * (eff - 2.0f)));
}

IME_API int ime_query_abbrev(ImeEngine* eng, const char* abbrev,
                             int max_results, ImeCandidate* out) {
    if (!eng || !abbrev || !out || max_results <= 0) return 0;
    std::string key(abbrev);
    if (key.size() < 2 || key.size() > 20) return 0;
    for (char c : key) {
        if (c < 'a' || c > 'z') return 0;   /* 简拼只认纯小写声母串 */
    }

    struct Merged {
        float weight;
        int is_user;
        int chars;
    };
    std::unordered_map<std::string, Merged> merged;

    uint64_t off = 0;
    if (eng->abbrev.find(key, &off)) {
        eng->abbrev.for_each(off, [&](const char* w, uint16_t len, float wt,
                                      const char*, uint16_t) {
            std::string word(w, len);
            int chars = 0;
            for (unsigned char c : word) if ((c & 0xC0) != 0x80) ++chars;
            auto it = merged.find(word);
            if (it == merged.end() || wt > it->second.weight) {
                merged[word] = Merged{ wt, 0, chars };
            }
        });
    }

    /* 简拼学过的词（选过"你好"就会记在键 nh 下）同样置顶 */
    {
        std::vector<ime::UserHit> uh;
        eng->user.Exact(key, uh);
        for (const auto& h : uh) {
            int chars = 0;
            for (unsigned char c : h.word) if ((c & 0xC0) != 0x80) ++chars;
            /* 单字不是"缩写"（一个音节就是它自己）。老库里的
               bj→兵 这类误学条目不能在这里被当成 2 字母简拼命中。 */
            if (chars == 1) continue;
            float w = user_boost(UserEffectiveCount(h.count, h.last_day));
            auto it = merged.find(h.word);
            if (it == merged.end() || w > it->second.weight) {
                merged[h.word] = Merged{ w, 1, chars };
            }
        }
    }

    /* 全拼学过的词也要能被声母命中：dongsitong → 董思佟 学完，打 dst
       就要出「董思佟」。用户词库里的键是全拼，靠声母索引再折一次。 */
    {
        const auto& initials = UserInitials(eng);
        auto it = initials.find(key);
        if (it != initials.end()) {
            for (const auto& h : it->second) {
                float w = user_boost(h.second);
                auto mi = merged.find(h.first);
                if (mi == merged.end() || w > mi->second.weight) {
                    merged[h.first] = Merged{ w, 1, (int)key.size() };
                }
            }
        }
    }

    /* 输入几个字母就消耗几个字母：候选的字数即消耗量，
       打 nhma 时 你好(2) 之后还能继续拼 吗(ma) */
    std::vector<std::pair<std::string, Merged>> vec(merged.begin(), merged.end());
    int n = (int)std::min((size_t)max_results, vec.size());
    std::partial_sort(vec.begin(), vec.begin() + n, vec.end(),
                      [](const std::pair<std::string, Merged>& a,
                         const std::pair<std::string, Merged>& b) {
                          if (a.second.weight != b.second.weight)
                              return a.second.weight > b.second.weight;
                          return a.first < b.first;
                      });
    for (int i = 0; i < n; ++i) {
        const std::string& word = vec[i].first;
        size_t len = std::min(word.size(), sizeof(out[i].word) - 1);
        std::memcpy(out[i].word, word.data(), len);
        out[i].word[len] = '\0';
        out[i].weight = vec[i].second.weight;
        out[i].is_user = vec[i].second.is_user;
        out[i].pinyin_len = vec[i].second.chars;
    }
    return n;
}

IME_API int ime_query(ImeEngine* eng, const char* pinyin, int mode,
                      int max_edit, int max_results, ImeCandidate* out) {
    g_last_error.clear();
    if (!eng || !pinyin || !out || max_results <= 0) return 0;

    std::string py(pinyin);
    /* ' 只是音节分隔符，查词典时要把它去掉（xi'an 查的就是 xian 这个键） */
    if (py.find('\'') != std::string::npos) {
        std::string t;
        for (char c : py) if (c != '\'') t.push_back(c);
        py.swap(t);
    }
    std::vector<ime::QueryResult> hits;

    /* 精确匹配的候选块偏移：前缀/模糊查询时用它给完全匹配的词加权置顶。
       例：输入 kaifa，精确键 kaifa(开发) 应排在 kaifazhe(开发者) 之前。 */
    uint64_t exact_value = 0;
    bool has_exact = eng->fst.exact(py, &exact_value);

    if (mode == IME_QUERY_EXACT) {
        if (has_exact) hits.push_back({ exact_value, 0 });
    } else if (mode == IME_QUERY_FUZZY) {
        /* 所有平台统一：1→2→3 递进，展开成候选词后超过 64 就停止加深；
           最后按 距离→键盘远近→词频 排序，取前 64。 */
        auto kcost = [](const std::string& a, const std::string& b) {
            if (a.size() != b.size()) return 1;
            static const char* rows[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
            for (size_t k = 0; k < a.size(); ++k) {
                if (a[k] == b[k]) continue;
                int ra = -1, ca = -1, rb = -1, cb = -1;
                for (int r = 0; r < 3; ++r)
                    for (int i = 0; rows[r][i]; ++i) {
                        if (rows[r][i] == a[k]) { ra = r; ca = i; }
                        if (rows[r][i] == b[k]) { rb = r; cb = i; }
                    }
                if (ra < 0 || rb < 0) return 6;
                const int dr = std::abs(ra - rb), dc = std::abs(ca - cb);
                if (dr == 0) return dc;
                if (dr == 1) return 2 + (dc > 1 ? dc - 1 : 0);
                return 2 * dr + dc - 1;
            }
            return 0;
        };
        const int ceil = std::max(0, std::min(max_edit, 3));
        std::vector<ime::QueryResult> fh;
        const int start = (ceil == 0) ? 0 : 1;
        for (int d = start; d <= ceil; ++d) {
            fh.clear();
            eng->fst.fuzzy(py, d, &fh);
            std::unordered_set<std::string> seen;
            bool over = false;
            for (const auto& h : fh) {
                eng->cand.for_each(h.value, [&](const char* w, uint16_t len, float) {
                    if (over) return;
                    seen.emplace(w, len);
                    if (seen.size() > 64) over = true;
                });
                if (over) break;
            }
            if (over) break;
        }
        struct C { std::string w; float wt; int dist; int kc; };
        std::unordered_map<std::string, C> best;
        for (const auto& h : fh) {
            const int kc = kcost(py, h.key);
            eng->cand.for_each(h.value, [&](const char* w, uint16_t len, float wt) {
                std::string ws(w, len);
                auto it = best.find(ws);
                if (it == best.end()) {
                    best.emplace(ws, C{ ws, wt, h.edit_dist, kc });
                } else if (h.edit_dist < it->second.dist ||
                           (h.edit_dist == it->second.dist && kc < it->second.kc)) {
                    it->second = C{ ws, wt, h.edit_dist, kc };
                }
            });
        }
        std::vector<C> vec;
        vec.reserve(best.size());
        for (auto& kv : best) vec.push_back(std::move(kv.second));
        std::sort(vec.begin(), vec.end(), [](const C& a, const C& b) {
            if (a.dist != b.dist) return a.dist < b.dist;
            if (a.kc != b.kc) return a.kc < b.kc;
            if (a.wt != b.wt) return a.wt > b.wt;
            return a.w < b.w;
        });
        if (vec.size() > 64) vec.resize(64);
        const int fn = std::min((int)vec.size(), max_results);
        for (int i = 0; i < fn; ++i) {
            size_t len = std::min(vec[(size_t)i].w.size(), sizeof(out[i].word) - 1);
            std::memcpy(out[i].word, vec[(size_t)i].w.data(), len);
            out[i].word[len] = '\0';
            out[i].weight = vec[(size_t)i].wt;
            out[i].is_user = 0;
            out[i].pinyin_len = 0;   /* 只有 ime_query_phrase 会填有效值 */
        }
        return fn;
    } else {
        eng->fst.prefix(py, &hits);
    }

    /* 合并：同词去重，用户权重覆盖默认权重。
       key 用 string_view 指向候选表 mmap（引擎存活期间有效），
       省掉每条词的 std::string 构造；merged 只在本次调用内使用。 */
    struct Merged {
        float weight;
        int is_user;
    };
    std::unordered_map<std::string_view, Merged> merged;
    merged.reserve(hits.size() * 2 + 32);

    for (const auto& hit : hits) {
        /* 模糊命中按编辑距离平方衰减：d=1→1/2, d=2→1/5, d=3→1/10, d=5→1/26。
           用平方而不是线性，是为了让"打错一个键"稳赢"高频但差得远"的词。 */
        float decay = 1.0f;
        if (mode == IME_QUERY_FUZZY && hit.edit_dist > 0) {
            float d = (float)hit.edit_dist;
            decay = 1.0f / (1.0f + d * d);
        }
        /* 来自精确拼音块的候选：加一个大常数置顶。
           用 e.weight 本身不加常数，而是靠这个 boost，保证
           "开发"(kaifa 精确) 排在 "开发者"(kaifazhe 前缀) 前面。 */
        const bool from_exact = has_exact && hit.value == exact_value;
        eng->cand.for_each(hit.value, [&](const char* w, uint16_t len, float wt) {
            std::string_view key(w, len);
            float weight = wt * decay + (from_exact ? 10000.0f : 0.0f);
            auto it = merged.find(key);
            if (it == merged.end()) {
                merged.emplace(key, Merged{ weight, 0 });
            } else if (weight > it->second.weight) {
                it->second.weight = weight;
            }
        });
    }

    /* 用户词：精确命中必出；前缀/模糊模式下把用户学过的词也纳入补全。
       UserHit 里的词是临时 std::string，先搬进 pool 保活，view 才不会悬空。
       pool 必须声明在函数作用域：merged 里存的是指向它的 string_view，
       排序/输出阶段还要用——以前放在块里，块一结束 view 全悬空（UB）。
       用 deque 而不是 vector：push_back 不让元素引用失效（SSO 短词
       的字符就存在元素里，vector 扩容会搬走）。 */
    std::deque<std::string> keep_pool;
    {
        std::vector<ime::UserHit> uh;
        eng->user.Exact(py, uh);
        if (mode != IME_QUERY_EXACT) {
            eng->user.Prefix(py, uh);
        }
        for (const auto& h : uh) keep_pool.push_back(h.word);
        for (size_t i = 0; i < uh.size(); ++i) {
            /* 说得通的才要：老版本学进去的垃圾词（键 1 个音节、词 3 个字）
               在这里被挡掉，不用等着清词库也就不再显示 */
            if (!WordFitsPinyinQuery(uh[i].pinyin, uh[i].word)) continue;
            float w = user_boost(UserEffectiveCount(uh[i].count, uh[i].last_day));
            std::string_view key(keep_pool[i]);
            auto it = merged.find(key);
            if (it == merged.end() || w > it->second.weight) {
                merged[key] = Merged{ w, 1 };
            }
        }
    }

    /* 专业领域词库（设置页按需下载）：精确拼音命中直接注入，权重乘
       kQueryWeightBoost（1.5×）——用户主动勾选了领域词库，其词就该
       明显压过普通词典的前缀命中（100~700 量级），但仍低于词典精确
       命中（≥10000）和用户词（>100000）。只做精确命中、不做前缀/
       模糊：领域词多是多字专名，用户按全拼打完整词；词同样进
       keep_pool 保活。
       这里走节流版 ensure_fresh_throttled：本函数被整句 DP 每条边调用，
       挂专业词库后每边的 opendir/stat 风暴在移动端累积成毫秒级延迟；
       窗口内（默认 150ms）只全量核对一次，下载/勾选变化最多晚一拍生效。
       unified 层（每击键一次）仍走全量 ensure_fresh 保底即时性。 */
    eng->pro.ensure_fresh_throttled();
    if (eng->pro.ready()) {
        std::vector<std::pair<std::string, float>> ph;
        eng->pro.Exact(py, &ph);
        for (const auto& pe : ph) {
            if (!WordFitsPinyinQuery(py, pe.first)) continue;
            keep_pool.push_back(pe.first);
            std::string_view key(keep_pool.back());
            const float w = pe.second * ime::kQueryWeightBoost;
            auto it = merged.find(key);
            if (it == merged.end() || w > it->second.weight) {
                merged[key] = Merged{ w, 0 };
            }
        }
    }

    /* 排序：权重降序，同权重按词升序保证稳定 */
    std::vector<std::pair<std::string_view, Merged>> vec(merged.begin(), merged.end());
    int n = (int)std::min((size_t)max_results, vec.size());
    /* 只要前 max_results 条，用 partial_sort 就够：模糊命中上万条时
       全排序是 O(N log N)，这里降到 O(N log K)。 */
    std::partial_sort(vec.begin(), vec.begin() + n, vec.end(),
                      [](const std::pair<std::string_view, Merged>& a,
                         const std::pair<std::string_view, Merged>& b) {
                          if (a.second.weight != b.second.weight)
                              return a.second.weight > b.second.weight;
                          return a.first < b.first;
                      });


    for (int i = 0; i < n; ++i) {
        const std::string_view& word = vec[i].first;
        size_t len = std::min(word.size(), sizeof(out[i].word) - 1);
        std::memcpy(out[i].word, word.data(), len);
        out[i].word[len] = '\0';
        out[i].weight = vec[i].second.weight;
        out[i].is_user = vec[i].second.is_user;
        out[i].pinyin_len = 0;   /* 只有 ime_query_phrase 会填有效值 */
    }
    return n;
}

/* 分阶段候选的规模上限。整句解码放宽到 64 字母，词组 DP 也要跟上；
   单段最多长到 6 个字（成语 4 字，够覆盖绝大多数常用词）。 */
static const int kNunitMax = 64;
static const int kMaxSegChars = 20;   /* 单个词最多 20 字（长专名要能整词命中） */

/* 整串纠错核心实现；deep=false 时只做整串编辑距离 1 的整词查找，
   跳过"相邻音节/补字母再整句解码"这类贵路径（正常句子词组阶段用）。 */
static int QueryCorrect(ImeEngine* eng, const char* input,
                        int max_results, ImeCandidate* out, bool deep);

IME_API int ime_query_phrase(ImeEngine* eng, const char* pinyin,
                             int max_results, ImeCandidate* out) {
    if (!eng || !pinyin || !out || max_results <= 0) return 0;

    std::vector<std::string> units;
    if (!SplitUnits(pinyin, units)) return 0;
    int nunit = (int)units.size();
    if (nunit > kNunitMax) nunit = kNunitMax;

    /* 前缀串：prefixes[k] = 前 k 个单位连起来 */
    std::vector<std::string> prefixes(nunit + 1);
    for (int i = 1; i <= nunit; ++i) {
        prefixes[i] = prefixes[i - 1] + units[i - 1];
    }

    /* ---- 1) 求每个区间 [a,b) 的最高词权（恰好 b-a 个汉字） ----
       把词权与字权放一起比大小是跨量纲的：成语 4 个字、词频天然低
       （岂有此理 255），而单字"其"有 381，任何阈值都会把成语否掉。
       所以这里只负责收集事实，由下面的 DP 决定该切多长。 */
    const int W = nunit + 1;
    std::vector<float> topw((size_t)W * W, 0.0f);

    /* 取某个完整拼音键下"恰好 want 字"的最高权重（已扣 10000 置顶常数）。
       这里必须用 EXACT 而不是 PREFIX：区间拼音都是音节边界对齐的完整键，
       EXACT 是 O(1) 定位（0.3~7 us），而 PREFIX 要遍历整棵子树再全排序
       ——实测 PREFIX("qi") 需要 10.7 ms，会让输入法打字明显卡顿。 */
    auto scan_exact = [&](const std::string& py, int want) -> float {
        ImeCandidate buf[96];
        int n = ime_query(eng, py.c_str(), IME_QUERY_EXACT, 0, 96, buf);
        for (int i = 0; i < n; ++i) {
            if (Utf8CharCount(buf[i].word) != want) continue;
            return buf[i].weight > 10000.0f ? buf[i].weight - 10000.0f : buf[i].weight;
        }
        return 0.0f;
    };

    std::vector<std::string> tails;
    for (int a = 0; a < nunit; ++a) {
        for (int b = a + 1; b <= nunit && b - a <= kMaxSegChars; ++b) {
            int want = b - a;
            bool all_whole = true;
            for (int t = a; t < b; ++t) {
                if (!IsWholeSyllable(units[t])) { all_whole = false; break; }
            }
            float best = 0.0f;
            if (all_whole) {
                best = scan_exact(prefixes[b].substr(prefixes[a].size()), want);
            } else {
                /* 末尾是半音节（went 的 t）：展开成所有可能的完整音节逐个精确查，
                   t → ta/tai/tan/tang/tao/ti/tian/... 几十次 EXACT 也就几十微秒，
                   比 PREFIX("went") 遍历 wen 整棵子树快两个数量级。 */
                std::string head;
                for (int t = a; t + 1 < b; ++t) head += units[t];
                tails.clear();
                ExpandPartialSyllable(units[b - 1], tails);
                for (const auto& t : tails) {
                    float w = scan_exact(head + t, want);
                    if (w > best) best = w;
                }
            }
            topw[(size_t)a * W + b] = best;
        }
    }

    /* ---- 2) DP：把整串切成尽量少的段，每段都能对上"同字数"的词 ----
       qiyoucili  → 整串 1 段 = 岂有此理
       youwenti   → you|wenti（2 段；优文|ti 也是 2 段，靠权重和判负）
       yiranyouwenti → yiran|you|wenti（3 段，无法更少）
       haibushi   → hai|bushi（还 + 不是，胜过 海捕|是） */
    struct Status { int segs; float score; int prev; bool ok; };
    std::vector<Status> dp(nunit + 1);
    dp[0] = Status{0, 0.0f, -1, true};
    for (int k = 1; k <= nunit; ++k) {
        dp[k] = Status{0, 0.0f, -1, false};
        int from = k - kMaxSegChars;
        if (from < 0) from = 0;
        for (int j = from; j < k; ++j) {
            if (!dp[j].ok) continue;
            float w = topw[(size_t)j * W + k];
            if (w <= 0.0f) continue;
            int segs = dp[j].segs + 1;
            float score = dp[j].score + std::log10(w + 1.0f);
            if (!dp[k].ok || segs < dp[k].segs ||
                (segs == dp[k].segs && score > dp[k].score)) {
                dp[k].segs = segs;
                dp[k].score = score;
                dp[k].prev = j;
                dp[k].ok = true;
            }
        }
    }

    /* 取"能完整覆盖的最长前缀"的最优切分，再回溯出它第一段的长度 */
    int cover = nunit;
    while (cover > 0 && !dp[cover].ok) --cover;
    int match_k = 0;
    if (cover > 0) {
        int e = cover;
        while (dp[e].prev > 0) e = dp[e].prev;
        match_k = e;          /* 第一段 = [0, match_k) */
    }

    /* ---- 3) 从开头起所有"能成词的段"，段长的排前面 ----
       lajixiang → lajixiang(垃圾箱) / laji(垃圾) / la(啦拉喇辣…)
       三段都是合法的起手：想整词就选第一条，想先上「垃圾」再接着打
       xiang 就选第二条。原来只取 DP 选中的那一段（整串被吃干净就只查
       整串），「垃圾」这种次长段从来没被查过——候选从三字词直接掉到
       首音节单字，看着像排序错了，实际是中间那段根本没进列表。 */
    const int total = (int)prefixes[nunit].size();   /* 字母数，不含 ' */
    bool whole_covered = false;
    bool has_multiword = false;   /* 精确/前缀段是否已给出多字词 */

    /* 统一排序：先分层（纠正 > 长段词 > 短段词 > 单字），
       同层内再按 log 词频 + 上下文 bigram + 最近使用打分。
       分层必须保留：跨层比大小会让 4 字成语输给高频 2 字词。 */
    struct Ranked {
        ImeCandidate cand;
        int group;
        float score;
    };
    std::vector<Ranked> ranked;
    auto add_ranked = [&](const ImeCandidate& c, int group) {
        const float w = c.weight > 1.0f ? c.weight : 1.0f;
        float score = std::log10(w + 1.0f);
        if (!eng->last_word.empty()) {
            score += ContextBonus(eng, eng->last_word, c.word);
        }
        for (const auto& r : eng->recent_words) {
            if (r == c.word) {
                score += 0.35f;
                break;
            }
        }
        ranked.push_back(Ranked{c, group, score});
    };

    std::vector<ImeCandidate> buf(512);
    for (int k = nunit; k >= 1; --k) {
        if (topw[(size_t)0 * W + k] <= 0.0f) continue;   /* 这段成不了词 */
        const std::string& key = prefixes[k];
        const int seg_len = (int)key.size();

        /* EXACT：本键下的全部同字数词，权重已降序 */
        int n = ime_query(eng, key.c_str(), IME_QUERY_EXACT, 0, 512, buf.data());
        for (int i = 0; i < n; ++i) {
            if (Utf8CharCount(buf[i].word) != k) continue;
            ImeCandidate c = buf[i];
            c.pinyin_len = seg_len;
            if (k >= 2) has_multiword = true;
            if (c.pinyin_len == total && Utf8CharCount(c.word) >= 2) {
                whole_covered = true;
            }
            add_ranked(c, 5000 + k * 10 + 9);
        }

        /* 只给 DP 选中的那段补前缀扩展词：打 kaifa 也能看到"开放(kaifang)"。
           单音节前缀（如 qi）的子树太大，PREFIX 要 10ms，直接跳过。

           这些词的拼音比匹配段长，pinyin_len 用负数标记：绝对值仍是
           "吃掉几个字母"（上屏时按它切），负号告诉调用方"这个词的完整
           拼音不是这段，别拿它学词"。不标记的话，打 kaifa 选「开放」
           会写成 kaifa → 开放，下次打 kaifa 就把「开放」顶到第一位，
           而它真正该出现的时机是 kaifang。 */
        if (k == match_k && match_k >= 2) {
            n = ime_query(eng, key.c_str(), IME_QUERY_PREFIX, 0, 512, buf.data());
            for (int i = 0; i < n; ++i) {
                if (Utf8CharCount(buf[i].word) != match_k) continue;
                ImeCandidate c = buf[i];
                c.pinyin_len = -seg_len;
                has_multiword = true;
                add_ranked(c, 5000 + k * 10 + 1);
            }
        }
    }

    /* 整串没有任何词把它完整吃掉时（封航只吃了前 8 个字母 fenghang，
       末尾 ling 还悬着），多半是某个音节的字母打错/漏打了。
       模糊纠正命中的整词置顶，原本的精确结果（部分词 + 单字）保留在后面。
       正常输入不会进来——kaifa→开发(5/5)、nihao→你好(5/5) 都算完整覆盖。 */
    /* 注意：正常整句/半成品输入（已经有词段命中，如 xianzaijidianle 的
       现在/几点）绝不能进整串纠错——那会跑编辑距离模糊搜索（10ms 级）。
       只有"整串切出来的全是单字、没有任何多字词"（fenghangling、beijng、
       haijeyia 这类真打错或漏字的串）才值得做一次整串纠正。 */
    if (!whole_covered && std::strchr(pinyin, '\'') == nullptr) {
        /* 只要 top5：d=1/2/3 一共能命中几十个近似词，全铺出来会把
           用户真正的意图（第一个）淹掉，也挤掉后面的精确候选。
           已经有词段命中（has_multiword）时只做整串 d=1 的整词纠正
           （fenghangling→凤凰岭），不做贵的相邻音节/补字母整句重解。 */
        const int kCorrectTop = 5;
        ImeCandidate fixed[kCorrectTop];
        const int fcn = QueryCorrect(eng, pinyin, kCorrectTop, fixed,
                                     !has_multiword);
        for (int i = 0; i < fcn; ++i) add_ranked(fixed[i], 100000);
    }

    /* 追加首单位的单字列表，方便直接逐字起手 */
    std::vector<ImeCandidate> first(256);
    int fn = ime_query(eng, units[0].c_str(), IME_QUERY_EXACT, 0, 256, first.data());
    int first_len = (int)units[0].size();
    if (fn == 0) {
        fn = ime_query(eng, units[0].c_str(), IME_QUERY_PREFIX, 0, 256, first.data());
    }
    for (int i = 0; i < fn; ++i) {
        if (Utf8CharCount(first[i].word) != 1) continue;
        ImeCandidate c = first[i];
        c.pinyin_len = first_len;
        add_ranked(c, 0);
    }

    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const Ranked& a, const Ranked& b) {
                         if (a.group != b.group) return a.group > b.group;
                         if (a.score != b.score) return a.score > b.score;
                         return a.cand.weight > b.cand.weight;
                     });

    /* 单字候选最多 3 个，避免同质候选占满候选窗。
       注意 k=1 段的 EXACT 单字（group=5019）不受这条限制，
       单音节/无词输入的同音字本来就全部输出，外壳把上限放大即可看到。 */
    std::unordered_set<std::string> seen;
    std::vector<ImeCandidate> result;
    int singles = 0;
    for (const auto& r : ranked) {
        if ((int)result.size() >= max_results) break;
        if (!seen.insert(r.cand.word).second) continue;
        if (r.group == 0) {
            if (singles >= 3) continue;
            ++singles;
        }
        result.push_back(r.cand);
    }

    int n = (int)result.size();
    for (int i = 0; i < n; ++i) out[i] = result[i];
    return n;
}

IME_API int ime_query_mix(ImeEngine* eng, const char* input,
                          int max_results, ImeCandidate* out) {
    if (!eng || !input || !out || max_results <= 0) return 0;
    if (!eng->abbrev.valid()) return 0;   /* 没有简拼索引就无从折键 */
    const std::string in(input);
    if (in.size() < 3 || in.size() > 16) return 0;
    for (char c : in) {
        if (c < 'a' || c > 'z') return 0;   /* 混拼只认纯小写字母 */
    }
    /* 整串本身就是合法拼音（xiexie / dapeng）时不该走混拼：
       "xiexie" 能被切成 xiexi|e 而误命中"谢谢"，虽然结果对，
       但会让全拼路径的排序权重失去意义。重复音节词尤其容易踩。 */
    if (CanSplitAll(in)) return 0;

    /* 1) 取最长的、能完整切成音节的前缀。后面的剩余字母就是"只打了声母"的部分。
          fenghl    → 前缀 feng,   剩余 hl
          fenghuol  → 前缀 fenghuo, 剩余 l
       整个输入本身就是一个合法拼音时（fenghuo），剩余为空，交给全拼路径。 */
    size_t pre_len = 0;
    for (size_t i = in.size() - 1; i >= 2; --i) {
        if (CanSplitAll(in.substr(0, i))) {
            pre_len = i;
            break;
        }
    }
    if (pre_len == 0 || pre_len >= in.size()) return 0;

    const std::string prefix = in.substr(0, pre_len);
    const std::string rest = in.substr(pre_len);
    /* 剩余每个字母对应一个音节；最长的词 6 个音节，前缀至少 1 个 */
    if (rest.size() > 5) return 0;

    /* 前缀的音节切分可能不止一种（xian 可切 xian，也可切 xi+an），
       每种切分折出的简拼键不同，全部试一遍。数量上限 8 防病态输入。 */
    std::vector<std::vector<std::string>> cuts;
    {
        std::vector<std::string> cur;
        EnumSplits(prefix, 0, cur, &cuts, 8);
    }
    if (cuts.empty()) return 0;

    /* 2) 查简拼索引，再用候选自带的拼音校验前缀
     
       为什么不遍历 FST 子树：feng 前缀有上万条词键，逐条切音节实测 29ms，
       xian 前缀 61ms，输入法不能接受。改成"把混拼输入折成简拼键"：
         fenghl → feng 的首字母 f + 剩余声母 hl = fhl
       直接命中索引里「风火轮/凤凰路」那几十条，再用 py 校验 py 是否真以
       feng 开头，一次查询只剩几十次字符串比较。 */
    /* 词的拼音必须以这段全拼按“完整音节”开头：dai/dan 不能算作 da 的前缀 */
    auto has_prefix_syllables = [](const char* py, uint16_t pylen,
                                   const std::string& pre) {
        if (!py || pylen < pre.size()) return false;
        if (std::memcmp(py, pre.data(), pre.size()) != 0) return false;
        if (pylen == pre.size()) return true;
        for (int len = (int)pre.size() + 1;
             len <= (int)pre.size() + 6 && len <= (int)pylen; ++len) {
            if (SyllableIndex::IsSyllable(std::string(py, (size_t)len), 0, len))
                return false;
        }
        return true;
    };

    /* 判断一个词能否以“前面全拼、末尾声母”的混拼方式覆盖整段 t：
       t=dab → 打包(da|b)，t=fenghl → 风火轮。 */
    auto match_whole = [&](const std::string& t,
                           std::vector<std::pair<std::string, float>>* out) {
        if (t.size() < 3) return;
        size_t p_len = 0;
        for (size_t i = t.size() - 1; i >= 2; --i) {
            if (CanSplitAll(t.substr(0, i))) { p_len = i; break; }
        }
        if (p_len == 0 || p_len >= t.size()) return;
        const std::string p = t.substr(0, p_len);
        const std::string r = t.substr(p_len);
        if (r.size() > 5) return;
        std::vector<std::vector<std::string>> cs;
        {
            std::vector<std::string> cur;
            EnumSplits(p, 0, cur, &cs, 8);
        }
        for (const auto& cut : cs) {
            std::string k;
            k.reserve(cut.size() + r.size());
            for (const auto& s : cut) k.push_back(s[0]);
            k += r;
            uint64_t off = 0;
            if (!eng->abbrev.find(k, &off)) continue;
            eng->abbrev.for_each(off, [&](const char* w, uint16_t wl, float wt,
                                          const char* py, uint16_t pl) {
                if (!py || pl <= p_len) return;
                if (!has_prefix_syllables(py, pl, p)) return;
                out->emplace_back(std::string(w, wl), wt);
            });
        }
    };

    std::unordered_map<std::string, float> merged;
    std::unordered_set<std::string> user_words;
    /* 1) 整串恰好是（混拼的）一个词 */
    {
        std::vector<std::pair<std::string, float>> whole;
        match_whole(in, &whole);
        for (const auto& w : whole) {
            auto it = merged.find(w.first);
            if (it == merged.end() || w.second > it->second) merged[w.first] = w.second;
        }
    }
    /* 用户词库：混拼同样要能命中用户学过的短语。
       学习时词组按“规范声母键”存（打包上传 存在 dbsc 下），
       所以除了原串，还要用折出的简拼键去查。
       派生键命中还要过和词典路径同一道「词的拼音必须以全拼前缀
       按完整音节开头」的校验：否则「kd」学过 看到 之后，打
       「kend」（ken+d，折键也是 kd）会让 看到 抢走置顶，
       把前缀补全的 肯定 挤下去。原串命中不受此限。 */
    {
        struct UKey { std::string key; std::string pre; };   /* pre 空 = 原串 */
        std::vector<UKey> ukeys;
        ukeys.push_back(UKey{ in, std::string() });
        for (const auto& cut : cuts) {
            std::string uk, pre;
            uk.reserve(cut.size() + rest.size());
            for (const auto& s2 : cut) { uk.push_back(s2[0]); pre += s2; }
            uk += rest;
            ukeys.push_back(UKey{ std::move(uk), std::move(pre) });
        }
        /* 词的拼音从简拼索引条目里拿：词不在该键下就没法校验，保守拒绝 */
        auto word_fits_pre = [&](const std::string& uk, const std::string& word,
                                 const std::string& pre) {
            uint64_t off = 0;
            if (!eng->abbrev.find(uk, &off)) return false;
            bool ok = false;
            eng->abbrev.for_each(off, [&](const char* w, uint16_t wl, float,
                                          const char* py, uint16_t pl) {
                if (ok) return;
                if (wl == word.size() &&
                    std::memcmp(w, word.data(), wl) == 0 &&
                    has_prefix_syllables(py, pl, pre)) {
                    ok = true;
                }
            });
            return ok;
        };
        for (const auto& uk : ukeys) {
            std::vector<ime::UserHit> uh;
            eng->user.Exact(uk.key, uh);
            for (const auto& h : uh) {
                /* 学习端存的本来就是声母键（dbsc），用 Query 的完整拼音校验会误杀 */
                if (!WordFitsPinyinLearn(uk.key, h.word)) continue;
                if (!uk.pre.empty() && !word_fits_pre(uk.key, h.word, uk.pre)) continue;
                float w = user_boost(UserEffectiveCount(h.count, h.last_day));
                user_words.insert(h.word);
                auto it = merged.find(h.word);
                if (it == merged.end() || w > it->second) merged[h.word] = w;
            }
        }
    }

    /* 2) 多词组合：枚举词边界。前一个词可以用混拼（全拼 + 末尾声母），
       后面按声母解码。dabsc = 打包(da|b) + 上传(s|c)。
       只取首词段长 <=4（即常见两字词），避免把 damoxng 这类错拼拆成
       "大模型 + 那个/能够" 的噪声组合。 */
    for (size_t s = 3; s <= 4 && s + 2 <= in.size(); ++s) {
        std::vector<std::pair<std::string, float>> firsts;
        match_whole(in.substr(0, s), &firsts);
        if (firsts.empty()) continue;
        const std::string right = in.substr(s);
        if (right.size() < 2 || right.size() > 3) continue;
        std::vector<DecodedInitials> tails;
        DecodeInitials(eng, right, 24, &tails, false);
        for (const auto& f : firsts) {
            for (const auto& t : tails) {
                if (t.words.empty()) continue;
                std::string joined = f.first;
                for (const auto& w : t.words) joined += w;
                if (joined.size() >= sizeof(out[0].word)) continue;
                float sc = std::log10(f.second + 1.0f) + t.score +
                           ContextBonus(eng, f.first, t.words.front());
                auto it = merged.find(joined);
                if (it == merged.end() || sc > it->second) merged[joined] = sc;
            }
        }
    }
    if (merged.empty()) return 0;

    std::vector<std::pair<std::string, float>> vec(merged.begin(), merged.end());
    int n = (int)std::min((size_t)max_results, vec.size());
    std::partial_sort(vec.begin(), vec.begin() + n, vec.end(),
                      [](const std::pair<std::string, float>& a,
                         const std::pair<std::string, float>& b) {
                          if (a.second != b.second) return a.second > b.second;
                          return a.first < b.first;
                      });
    for (int i = 0; i < n; ++i) {
        size_t len = std::min(vec[i].first.size(), sizeof(out[i].word) - 1);
        std::memcpy(out[i].word, vec[i].first.data(), len);
        out[i].word[len] = '\0';
        out[i].weight = vec[i].second;
        out[i].is_user = user_words.count(vec[i].first) ? 1 : 0;
        /* 混拼一次吃掉整个输入：fenghl 选“风火轮”后没有剩余字母可继续拼 */
        out[i].pinyin_len = (int)in.size();
    }
    return n;
}

/* 候选词的字节必须是一整串合法 UTF-8。词典偏移读错位时会把「半个汉字 +
   相邻的权重字节」当成词，经 UTF-16 转换后剩下的尾巴就成了 0js / #js 这种
   拉丁垃圾——它还会因为假权重很高抢到候选第一位。 */
bool CandUtf8Valid(const char* s) {
    if (s == nullptr) return false;
    const unsigned char* p = (const unsigned char*)s;
    const size_t n = std::strlen(s);
    size_t i = 0;
    while (i < n) {
        const unsigned c = p[i];
        int len = 0;
        if (c < 0x80) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        else return false;
        if (i + (size_t)len > n) return false;   /* 尾部缺续字节 */
        for (int k = 1; k < len; ++k) {
            if ((p[i + (size_t)k] & 0xC0) != 0x80) return false;
        }
        /* 过长编码 / 超范围码点同样算脏数据 */
        if (len == 2 && c < 0xC2) return false;
        if (len == 3 && c == 0xE0 && p[i + 1] < 0xA0) return false;
        if (len == 4 && (c > 0xF4 || (c == 0xF0 && p[i + 1] < 0x90))) return false;
        i += (size_t)len;
    }
    return n > 0;
}

static bool IsPureAsciiWord(const std::string& s) {
    for (unsigned char c : s) {
        if (c >= 0x80) return false;
    }
    return !s.empty();
}

/* 纯字母输入下，纯 ASCII 候选只留"跟输入拼得出关系"的：
     androidjava → android/java（字母消掉符号正好是输入）
     c → C++ / d → %d（符号外只剩输入里的那个字母）
   0js / #js / 7js 这类跟输入毫无关系的拉丁串一律丢掉。 */
static bool AsciiCandidateMatches(const std::string& word, const std::string& in) {
    std::string a;
    a.reserve(word.size());
    for (char c : word) {
        if (c >= 'A' && c <= 'Z') a.push_back((char)(c - 'A' + 'a'));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) a.push_back(c);
    }
    if (a.empty()) return false;
    auto is_subseq = [](const std::string& x, const std::string& y) {
        size_t j = 0;
        for (size_t i = 0; i < y.size() && j < x.size(); ++i) {
            if (x[j] == y[i]) ++j;
        }
        return j == x.size();
    };
    return is_subseq(a, in) || is_subseq(in, a);
}

/* ------------------------------------------------------------------ */
/* 端侧神经重排（msime/pinyin-ime-keystroke-reranker-8M，ONNX）：       */
/* 整句候选（DecodeSentence 的 n-best）交给字级因果 LM 按左上下文重新   */
/* 打分。aishell 800 例实测：PMI top-1 74.1% → 模型空上文 90.9% →      */
/* 带上文 93.3%（纯模型分优于 PMI 混合分）。                            */
/*                                                                     */
/* 打分方式＝无条件按模型分翻盘（置信度门 P4 标定后默认关闭，阈值 0）： */
/*   P4 在 997 句评测集（LCCC 留出）上扫门阈值 0.0~1.2，越小越好，0.0 比  */
/*   旧默认 0.30 全拼 top-1 +2.9pp（无上下文 64.69→67.60%）/ +3.6pp      */
/*   （带上下文 65.60→69.21%）。旧注释里「0.30 + aishell 93.3%」是在     */
/*   aishell 800 例上调的，到了口语/网络语混合的 LCCC 上 0.30 挡掉了太  */
/*   多正确翻盘（PMI 只认词频，救不了「哪能不想 / 我骗过你吗」这类）。  */
/*   代价：LM 在少数短句里用常见词盖掉口语专名（玩暖暖吗→完暖暖吗、     */
/*   东四同→冻死同），净收益仍大幅为正（+29 句 / 997）；P5 用特征模型再修。*/
/*   另试过纯模型分 × λ·PMI 混合（λ=0.5~5，单调变差）和按字数门控         */
/*   （≥4/5/6/7 字才重排，top-1 65.2~67.4 均低于全量 67.60），都弃用。    */
/*                                                                     */
/* 为什么不用「词频悬殊守卫」（dict log10 合计差）：实测它适得其反。    */
/* 单字切分的 dict 合计天然高于多字整词——的/想/偶/向 这类单字各自词频   */
/* 不低，加起来（奥的发言人 dict=16.6）反而超过整词切分（奥迪发言人     */
/* dict=11.8），守卫会否掉「限购」这种正确整词读法、还把「向偶/像偶」   */
/* 这种垃圾单字读法强行顶上去。单字 log10 词频合计与多字词词频合计      */
/* 量纲不可比，不能跨切分直接相减，故弃用。                             */
/*                                                                     */
/* 其它约束：只在整句候选内部重排，不动 merged/词组/混拼等其它候选源，  */
/* 也不改变 sent_credible / 句尾纠错的判定（它们基于重排前的精确整句     */
/* 分数，重排只影响整句候选的展示顺序）。                               */
/*                                                                     */
/* 上下文取最近上屏的词（recent_words，[0] 最新）：从队首起最多取 8 个、 */
/* 倒序拼成旧→新；重排器内部还会截到 64 字窗口。                         */
/* ------------------------------------------------------------------ */

/* 从 recent_words 构建旧→新的上屏上下文（取最近 kRerankContextWords 个词） */
static std::string RerankContextOf(const ImeEngine* eng) {
    static const size_t kRerankContextWords = 8;
    /* recent_words 是 [0] 最新（push_front 入、pop_back 丢最旧）。从队首起取
       前 kRerankContextWords 个（即最近的几个），再倒序拼成旧→新。
       旧实现从 rbegin（最旧端）起取，上屏词一旦超过 8 个，拿到的全是最旧词，
       最近上下文完全丢失——重排等于用几十词前的旧语境给当前候选打分。 */
    const std::string* recent[kRerankContextWords];
    size_t n = 0;
    for (const auto& w : eng->recent_words) {
        if (n == kRerankContextWords) break;
        if (!w.empty()) recent[n++] = &w;
    }
    std::string ctx;
    for (size_t i = n; i-- > 0;) {   /* 倒着拼 = 旧→新 */
        if (!ctx.empty()) ctx += ' ';
        ctx += *recent[i];
    }
    return ctx;
}

/* 对整句候选做神经重排：按模型分降序原地重排。
   返回 false 表示没动（重排器缺失/打分失败/候选不足 2 条/分数异常）。 */
static bool NeuralRerankSentences(ImeEngine* eng,
                                  std::vector<DecodedSentence>& sents) {
    if (!eng->reranker || sents.size() < 2) return false;

    /* 每条整句拼成连续文本（词间不加空格，与模型训练语料一致） */
    std::vector<std::string> joined(sents.size());
    for (size_t i = 0; i < sents.size(); ++i) {
        std::string j;
        for (const auto& w : sents[i].words) j += w;
        joined[i] = std::move(j);
    }

    std::vector<float> ms;
    if (!NeuralRerankScore(eng->reranker, RerankContextOf(eng), joined, ms)) {
        return false;
    }

#ifdef DAPENGIME_RERANK_DEBUG
    if (std::getenv("DAPENGIME_RERANK_DEBUG")) {
        std::fprintf(stderr, "[rerank] ctx='%s'\n",
                     RerankContextOf(eng).c_str());
        for (size_t i = 0; i < sents.size(); ++i) {
            std::string seg;
            for (const auto& w : sents[i].words) { seg += w; seg += "/"; }
            std::fprintf(stderr, "  [%zu] %s dict=%.3f pmi=%.3f model=%.4f\n",
                         i, seg.c_str(), (double)sents[i].dict,
                         (double)sents[i].score, (double)ms[i]);
        }
    }
#endif

    /* 置信度门（P4 网格标定后默认 0 = 关闭）：模型 top-1 与 top-2 的分差
       < kRerankConfidence 时保持 PMI 原序。P4 在 997 句评测集上扫
       0.0/0.1/0.2/0.3/0.5/0.8/1.2：threshold 越小越好，0.0（无条件按模型
       分翻盘）比旧默认 0.30 全拼 top-1 +2.9pp（无上下文 64.69→67.60）/
       +3.6pp（带上下文 65.60→69.21），故默认关闭门。
       混合 λ·PMI、最短字数门（MINCHARS）均实测劣于纯模型分，已弃用。
       实验旋钮 DAPENG_RERANK_CONF 可临时覆写（clamp 到 0..5）。 */
    static const float kRerankConfidence = []() {
        const char* v = std::getenv("DAPENG_RERANK_CONF");
        float f = (v && *v) ? (float)std::atof(v) : 0.0f;
        if (!(f >= 0.0f)) f = 0.0f;
        if (f > 5.0f) f = 5.0f;
        return f;
    }();
    float best = -INFINITY, second = -INFINITY;
    bool any_nan = false;
    for (float s : ms) {
        if (!std::isfinite(s)) { any_nan = true; break; }   /* 防御：异常分不翻盘 */
        if (s > best) { second = best; best = s; }
        else if (s > second) { second = s; }
    }
    if (any_nan || best - second < kRerankConfidence) {
        return false;   /* 模型证据不足（或分数异常），不翻盘 */
    }

    /* 模型有把握：按模型分降序做插入排序。比较器不是严格弱序的隐患在
       这里不存在（纯分数比较），但候选最多 4 条，插入排序线性且直观；
       mm 与 sents 同步搬移，保证「位置 b-1 的模型分」始终对得上。 */
    std::vector<float> mm = ms;
    for (size_t a = 1; a < sents.size(); ++a) {
        DecodedSentence cur = sents[a];
        const float cur_m = mm[a];
        size_t b = a;
        while (b > 0 && cur_m > mm[b - 1]) {
            sents[b] = sents[b - 1];
            mm[b] = mm[b - 1];
            --b;
        }
        sents[b] = cur;
        mm[b] = cur_m;
    }
    return true;
}

/* 整句嵌英文候选（用户打拼音+英文混输，如 wohenxihuanmeeting）：
   扫描输入里的 eng.bin 整词匹配（长度 ≥4——an/in/he 这类短词 eng.bin
   也收录但拼音串里到处都是，长度门槛挡掉；准入 freq>=1 全放行，junk
   碎片由去重替换规则 + 回溯约束 + 端侧模型负向过滤三道防线兜住，
   见下），按长度/词频取前几条、重叠区间去重；每处匹配把前后拼音分别
   解成整句（拼音部分必须可全切分），拼成「中文 + 英文词 + 中文」。
   英文词在句首/句中/句尾都行（meetinghenhao / womenmeeting /
   wohenxihuanmeeting）。
   plen 一律取负：上屏吃掉整串、不学词——混排词的拼音键没有意义，
   学进去会污染用户词库。
   返回写入 out 的条数（≤ max_results，按分数降序）。 */
static int MixedEnglishSentenceCandidates(ImeEngine* eng,
                                          const std::string& in,
                                          int max_results,
                                          ImeCandidate* out) {
    if (!eng->english.ready() || max_results <= 0) return 0;
    const size_t n_in = in.size();
    if (n_in < 5) return 0;   /* 最小组合：英文词 4 字母 + 中文 1 字母 */

    /* 1) 扫描英文整词匹配（substr 每次几十字节，64 字符输入也就几百次，
       相比后面 DecodeSentence 的毫秒级开销可忽略）。
       准入用 freq >= 1（全量放行）：eng.bin 是 37 万词全量词表（dwyl 打底），
       只有前 3 万有 SUBTLEX-US 真实词频，其余低频词全是 freq=1 兜底。旧门槛
       100 把 random(13)/share(88)/support(65)/load(37) 这些常用办公词全误杀；
       门槛 2 会误杀 align(1) 这类真词、且弄坏 fenghangling（hang 边界）。
       取 1 全放行后，junk 碎片（shish/mesh/ixia 这类拼音残段）由四道下游
       防线兜住：① 长度优先+同起点词频替换的去重规则（见下，junk 词形变体
       deadlines 不挤掉真词 deadline）；② 同形词低频过滤（见 3a：mang/
       angling 这类 freq=1 又能读拼音的歧义命中不出候选）；③ 回溯里同形词
       并入拼音段、拼音段必须可全切分；④ 端侧模型负向过滤（见函数尾部，
       模型分明显低的 junk 候选剔除）。词频只用于候选间相对排序与去重替换。

       freq>=1 也会放进一些「恰好也是英文词的拼音子串」（women=我们 就在英文词
       库里，freq 249）——但**不**在这里跳过它们：women(假) 和 mean=me+an(真)
       都是合法拼音，字符串本身分不出意图（试过用 CanSplitAll 一刀切，会误杀
       mean/support/load 这些真英文）。同形词的取舍交给 ② 的词频门槛与
       unified 层的打分门（混排分须明显高于纯整句才入窗）。误命中的代价只是
       多算一条混排候选（有界），输出不受影响。 */
    struct Match { size_t pos; size_t len; uint32_t freq; };
    std::vector<Match> matches;
    for (size_t i = 0; i + 4 <= n_in; ++i) {
        const size_t max_len = std::min<size_t>(12, n_in - i);
        for (size_t len = 4; len <= max_len; ++len) {
            uint32_t freq = 0;
            if (eng->english.HasWord(in.substr(i, len), &freq) && freq >= 1) {
                matches.push_back(Match{ i, len, freq });
            }
        }
    }
    if (matches.empty()) return 0;

    /* 2) 长度优先、再词频降序，重叠区间去重。上限 6 处——一句里可能嵌
       多个英文词（deliverable/align/messy…），要能一次全收下。
       长度优先是防「高频短词把长词切碎」：meeting 处 meet(448) 和
       meeting(168) 同时命中，按词频取 meet 的话剩下 suffix "ing"
       切不出拼音，整条混排候选会被丢；取长的 meeting 前后恰好干净。
       但长度优先对 freq=1 的 junk 词形变体失效：deadlineshishen… 里
       deadlines(9,freq=1) 比 deadline(8,freq=7) 长 1 字符，长度优先取
       junk 复数、多吃 1 个字符把后面拼音段切坏（…deadline+shishen… 变成
       deadlines+hishen…，整条候选崩掉）。故去重时加一条替换规则：已选
       词是 freq=1 junk、新候选与它**同起点且更短**（junk 复数/变形总是
       在真词后面加字母：deadlines=deadline+s）、且新候选 freq>1 真词时，
       用真词替换 junk。限定同起点前缀关系是防误替换：fenghangling 里
       angling(7,freq=1) 与 hang(4,freq=188) 只是区间重叠、不是词形变体
       （angling 是 ang+ling 合法拼音，回溯本就会并入拼音段），若按区间
       重叠替换会让 hang 冒出来当英文（风hang鸰 回归）。meeting(168) 词频
       高、也不满足 junk 条件，不受影响。 */
    std::sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) {
        if (a.len != b.len) return a.len > b.len;
        return a.freq > b.freq;
    });
    std::vector<Match> picked;
    for (const auto& m : matches) {
        bool overlap = false;
        size_t oi = 0;
        for (size_t k = 0; k < picked.size(); ++k) {
            const auto& p = picked[k];
            if (m.pos < p.pos + p.len && p.pos < m.pos + m.len) {
                overlap = true;
                oi = k;
                break;
            }
        }
        if (!overlap) {
            picked.push_back(m);
        } else if (picked[oi].freq == 1 && m.freq > 1 &&
                   m.pos == picked[oi].pos && m.len < picked[oi].len) {
            /* 同起点前缀的词形变体：junk 复数/变形（deadlines）被真词
               （deadline）替换。限定同起点，避免 angling/hang 这类区间
               重叠被误替换。 */
            picked[oi] = m;
        }
        if (picked.size() >= 6) break;
    }

    /* 3) 双路建候选，取并集后按分数排序：
       a) 单字嵌入（旧逻辑，对误命中鲁棒）：把每个选中英文词当作句中**唯一**
          英文词，其余整串当拼音解。误命中（恰好是英文词的拼音子串，如 women）
          在这条路里被自然忽略——只当拼音用。单个真英文词的场景（绝大多数）
          靠这条路；它不因拼音区里另有误命中而失败。
       b) 全串多词嵌入（新增，解多英文词长句）：用**全部**选中英文词把输入切成
          [拼音段, 英文词, …]，逐段解码拼接。旧版只有 a)，一句里多个英文词时
          其余英文词留在前/后缀里切不出拼音，整条候选全被丢，长句崩成纯整句
          解码（"…deliverable 要 align 一下…"只能出"我们"）。
       两路候选一起入池、按文本去重、按分数排；混排 vs 纯整句由 unified 层
       端侧模型仲裁（3.95）。分数 = 拼音段 PMI（英文词不加词频奖励，见下）。 */
    struct Cand { std::string text; float score; };
    std::vector<Cand> cands;
    auto dedup_push = [&](const std::string& t, float s) {
        if (t.empty() || t.size() >= sizeof(out[0].word)) return;  /* 截断会切坏 UTF-8 */
        for (const auto& c : cands) if (c.text == t) return;
        cands.push_back(Cand{ t, s });
    };

    /* picked 是按长度/词频挑的，按位置升序排回来以便顺序拼接 */
    std::sort(picked.begin(), picked.end(),
              [](const Match& a, const Match& b) { return a.pos < b.pos; });

    /* 解一个拼音段：必须能完整切拼音 + 解出整句。成功追加文本并累加句分；
       失败返回 false。 */
    auto decode_gap = [&](const std::string& gap, std::string* text, float* score) -> bool {
        if (gap.empty()) return true;
        if (!CanSplitAll(gap)) return false;
        std::vector<DecodedSentence> paths;
        if (DecodeSentence(eng, gap, 1, &paths) && !paths.empty()) {
            for (const auto& w : paths[0].words) *text += w;
            *score += paths[0].score;
            return true;
        }
        /* 单音节 / 单词间隙（的/要/是 这类）：DecodeSentence 拒绝单词句（词数
           <2 的路径全跳过、返回 false），这里退回逐音节精确查询取首选字。
           分数用词频 log 近似（与句内 wl 同量级），只供混排候选间相对排序——
           多英文词句通常纯整句本就解不出，打分门无论如何都放行。 */
        char syls[24][32];
        const int ns = ime_split_syllables(gap.c_str(), syls, 24);
        if (ns <= 0) return false;
        for (int i = 0; i < ns; ++i) {
            ImeCandidate cb[2];
            if (ime_query(eng, syls[i], IME_QUERY_EXACT, 0, 1, cb) <= 0) return false;
            *text += cb[0].word;
            const float wl = cb[0].weight > 10000.0f
                                 ? (cb[0].weight - 10000.0f) / 100.0f : 3.0f;
            *score += wl * 0.5f;
        }
        return true;
    };
    /* 英文词不再加词频奖励（word_bonus 已移除）：专业词典（中文）的领域
       加权对英文词典是例外——英文权重一抬高，song/long 这类「恰好也是英文
       词的高频拼音」混排候选就会被顶到正常中文整句前面（songyishouge 出
       song一手个 压过 送一首歌）。混排候选之间只按拼音段 PMI 排序；混排
       vs 纯整句的取舍交给端侧模型仲裁（见 unified 3.95），不再靠权重门。 */

    /* a) 单字嵌入：每个选中词当唯一英文词（前后整串当拼音） */
    for (const auto& m : picked) {
        const std::string word = in.substr(m.pos, m.len);
        /* 同形词 + 低词频 = 歧义 junk，不出混排候选：mang/angling 这类
           freq=1 的命中既能读英文又是合法拼音，拼音才是主读法。实测
           womenhenmang 里 mang(freq=1) 会切成 [womenhen|mang]，前缀
           "我们很" 的 PMI(1.92) 反超整句"我们很忙"(0.99) 把垃圾顶到
           第一；fenghangling 里 angling(freq=1) 同理。freq>=2 的同形词
           （hang=188/women=249/mean=1582）证据充分，保留。非拼音词
           （load/share/deadline/align）无歧义，不受此限。 */
        if (CanSplitAll(word) && m.freq < 2) continue;
        const std::string prefix = in.substr(0, m.pos);
        const std::string suffix = in.substr(m.pos + m.len);
        if (prefix.empty() && suffix.empty()) continue;   /* 纯英文另有置顶/尾部处理 */
        float score = 0.0f;   /* 无词频奖励，纯拼音段 PMI */
        std::string text;
        if (!decode_gap(prefix, &text, &score)) continue;
        text += word;
        if (!decode_gap(suffix, &text, &score)) continue;
        dedup_push(text, score);
    }

    /* b) 全串多词嵌入：回溯搜索最优 [拼音段|英文词] 切分。
       **只在 picked 里有 ≥2 个"切不成拼音"的确定英文命中时才跑**（真多英文
       信号）；纯中文 / 单英文词不触发，零额外开销——这点对性能关键：纯中文
       里即便有 women 这类拼音误命中，也凑不出 2 个非拼音命中，回溯根本不启动。
       回溯里每个命中可当英文词或弃用（并入拼音段），约束是切分里所有拼音段
       必须完整解出，取分数最高者。拼音子串误命中（omen 藏在 womende 里、
       women 是"我们"）当英文词会把拼音段切成解不出的碎片，回溯自动弃用；
       真英文词（project/deadline）切不成拼音、必须当英文，回溯保留。 */
    {
        int confident = 0;
        for (const auto& m : picked)
            if (!CanSplitAll(in.substr(m.pos, m.len))) ++confident;
        if (confident >= 2) {
            std::string best_text;
            float best_score = -1e9f;   /* 无词频奖励后分可为负，初始须够低 */
            bool found = false;
            int budget = 48;   /* 解码调用预算，防极端输入爆炸 */
            std::function<void(size_t, size_t, std::string, float, bool)> search =
                [&](size_t mi, size_t cursor, std::string text, float score, bool used_en) {
                    if (budget-- <= 0) return;
                    /* 收尾：cursor 到末尾整段当拼音。至少已用一个英文词、且含
                       中文（纯英文另有置顶/尾部处理）才算混排候选。 */
                    if (used_en) {
                        std::string tail = in.substr(cursor);
                        std::string t2 = text;
                        float s2 = score;
                        if (tail.empty() || decode_gap(tail, &t2, &s2)) {
                            bool has_cjk = false;
                            for (char c : t2) if ((unsigned char)c >= 0x80) { has_cjk = true; break; }
                            if (has_cjk && t2.size() < sizeof(out[0].word) && s2 > best_score) {
                                best_text = t2; best_score = s2; found = true;
                            }
                        }
                    }
                    /* 分支：把 j 及之后的某个命中当下一个英文词 */
                    for (size_t j = mi; j < picked.size(); ++j) {
                        if (budget-- <= 0) return;
                        const std::string word = in.substr(picked[j].pos, picked[j].len);
                        /* 本身是合法拼音的命中（women=我们、omen 这类同形词）
                           不当英文词——并入拼音段：拼音才是主读法，否则"我们
                           的project…"会错切成英文 women。真英文词切不成拼音，
                           不受此限。单词场景走 a) 路径，不走这里。 */
                        if (CanSplitAll(word)) continue;
                        const std::string gap = in.substr(cursor, picked[j].pos - cursor);
                        std::string g2 = text;
                        float gs = score;
                        if (!decode_gap(gap, &g2, &gs)) continue;   /* 这段切不出，此命中用不上 */
                        g2 += word;
                        search(j + 1, picked[j].pos + picked[j].len, g2, gs, true);
                    }
                };
            search(0, 0, std::string(), 0.0f, false);
            if (found) dedup_push(best_text, best_score);
        }
    }

    if (cands.empty()) return 0;

    /* 端侧模型负向过滤：把全部混排候选交给字级 LM 按上屏上下文打分，
       分差明显低于最佳者的剔除（junk 碎片误命中、同形词拼出的坏候选
       实测比正确候选低 0.5~0.8）。只删不排——排序仍由 PMI 决定：LM 在
       纯中文语料上训练，系统性偏向纯中文读法（share一下 vs 分享一下 它
       选后者），若参与排序会把用户明确想打的英文词压掉。负向过滤只负责
       「把明显不是人话的候选拿掉」，正向选择仍归 PMI + unified 打分门。
       阈值 0.45 由混输对照实验标定（好候选变体间分差 <0.3，junk 低
       0.5+）；DAPENG_MIX_JUNK_MARGIN 可临时覆写。重排器缺失/打分失败/
       分数异常时静默跳过。 */
    if (eng->reranker && cands.size() >= 2) {
        std::vector<std::string> texts;
        texts.reserve(cands.size());
        for (const auto& c : cands) texts.push_back(c.text);
        std::vector<float> ms;
        if (NeuralRerankScore(eng->reranker, RerankContextOf(eng), texts, ms)) {
            static const float kJunkMargin = []() {
                const char* v = std::getenv("DAPENG_MIX_JUNK_MARGIN");
                float f = (v && *v) ? (float)std::atof(v) : 0.45f;
                if (!(f > 0.0f)) f = 0.45f;
                return f;
            }();
            float best = -INFINITY;
            bool finite = true;
            for (float s : ms) {
                if (!std::isfinite(s)) { finite = false; break; }
                if (s > best) best = s;
            }
            if (finite) {
                std::vector<Cand> kept;
                kept.reserve(cands.size());
                for (size_t i = 0; i < cands.size(); ++i)
                    if (best - ms[i] < kJunkMargin) kept.push_back(cands[i]);
                if (!kept.empty()) cands.swap(kept);
            }
        }
    }

    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        return a.score > b.score;
    });
    int n_out = 0;
    for (const auto& c : cands) {
        if (n_out >= max_results) break;
        std::memset(&out[n_out], 0, sizeof(out[n_out]));
        std::strncpy(out[n_out].word, c.text.c_str(), sizeof(out[n_out].word) - 1);
        out[n_out].weight = c.score;
        out[n_out].is_user = 0;
        out[n_out].pinyin_len = -static_cast<int>(n_in);   /* 吃整串、不学词 */
        ++n_out;
    }
    return n_out;
}

/* 备选切分整句（实验开关 DAPENG_ALT_SPLIT=1，默认关闭）：
   默认网格按「合法整音节不许再拆」把 xian 切成 1 个音节（只能出「先/线」），
   要「西安」得手打 xi'an。这里对同一串纯字母输入，额外枚举「把某个合法
   整音节拆成两个合法音节」的备选切分（xian→xi|an、qie→qi|e…），用插入 '
   的串再跑 DecodeSentence，把产出并入 sents，交给后续 NeuralRerankSentences
   统一按模型分排序——解码端只负责召回两种读法，取舍交给模型。

   组合爆炸控制：
   - 只对「整段本身是完整合法音节」的单位尝试拆成恰好 2 个合法音节；
   - 每个单位只取第一个可拆点，备选输入总数上限 kMaxAltInputs；
   - 输出按整句文本去重，避免重复候选送模型。
   仅对纯字母输入（in 不含 '）生效：用户已手打 ' 时尊重其显式边界。 */
static void AltSplitSentences(ImeEngine* eng, const std::string& in,
                              std::vector<DecodedSentence>& sents) {
    if (in.empty() || in.size() > 64) return;
    std::vector<std::string> units;
    if (!SplitUnits(in, units)) return;
    std::unordered_set<std::string> seen;
    for (const auto& c : sents) {
        std::string j;
        for (const auto& w : c.words) j += w;
        seen.insert(std::move(j));
    }
    constexpr int kMaxAltInputs = 8;
    int added = 0;
    size_t pos = 0;
    for (size_t ui = 0; ui < units.size(); ++ui) {
        if (added >= kMaxAltInputs) break;
        const auto& u = units[ui];
        const size_t upos = pos;
        pos += u.size();
        if (!SyllableIndex::IsSyllable(u, 0, u.size())) continue;
        for (size_t k = 1; k < u.size(); ++k) {
            if (!SyllableIndex::IsSyllable(u, 0, k) ||
                !SyllableIndex::IsSyllable(u, k, u.size() - k)) continue;
            const std::string alt = in.substr(0, upos + k) + "'" + in.substr(upos + k);
            std::vector<DecodedSentence> paths;
            if (DecodeSentence(eng, alt, 4, &paths)) {
                for (auto& c : paths) {
                    /* 只留「拆点处恰好形成一个 2 字词」的候选：DecodeSentence
                       一条边覆盖 k 个音节 = 词字数 k，故从前往后累加词字数即
                       是该词的起始音节下标。要求第 ui 个音节起是一个 2 字词
                       （如 xian 拆点上的「西安」），滤掉两音节各拆单字的软
                       切分碎片（「我/要/起/哦」「我/要/先/在」）。 */
                    int syl = 0;
                    bool merged_word = false;
                    for (const auto& w : c.words) {
                        if (syl == (int)ui && Utf8CharCount(w) == 2) {
                            merged_word = true;
                            break;
                        }
                        syl += Utf8CharCount(w);
                    }
                    if (!merged_word) continue;
                    std::string j;
                    for (const auto& w : c.words) j += w;
                    if (seen.insert(std::move(j)).second) {
                        sents.push_back(std::move(c));
                    }
                }
            }
            ++added;
            break;   /* 每个单位只取第一个可拆点 */
        }
    }
}

IME_API int ime_query_unified(ImeEngine* eng, const char* input,
                              int max_results, ImeCandidate* out) {
    if (!eng || !input || !out || max_results <= 0) return 0;
    const std::string in(input);
    if (in.empty() || in.size() > 64) return 0;

    bool letters = true;
    int in_letters = 0;
    for (char c : in) {
        if (c >= 'a' && c <= 'z') ++in_letters;
        else letters = false;   /* 含 ' 也不算纯字母串 */
    }

    std::vector<ImeCandidate> merged;
    merged.reserve((size_t)max_results);
    std::unordered_set<std::string> seen;
    auto push = [&](const ImeCandidate& c) {
        if ((int)merged.size() >= max_results) return;
        if (c.word[0] == '\0') return;
        /* 脏数据三道闸：非法 UTF-8、NaN 权重、跟输入无关的拉丁串 */
        if (!CandUtf8Valid(c.word)) return;
        if (!(c.weight == c.weight)) return;
        if (letters) {
            const std::string w(c.word);
            if (IsPureAsciiWord(w) && !AsciiCandidateMatches(w, in)) return;
        }
        if (!seen.insert(c.word).second) return;
        /* 纯英文候选在源头打负号（只上屏不学词）：unified 是各平台
           外壳的唯一入口，负号在这里打上，ImeSession、JNI DoQuery、
           直调宿主拿到的都是同一信号，谁也不用再自己翻号。|plen| 仍是
           选中消耗的字母数（ime_english 按 min(词长, 输入长) 给），
           与 phrase/T9 的负 plen 惯例一致。 */
        ImeCandidate mc = c;
        if (mc.pinyin_len > 0 && IsPureLowerEnglish(mc.word)) {
            mc.pinyin_len = -mc.pinyin_len;
        }
        merged.push_back(mc);
    };

    /* 混拼用户词置顶：dbsc→打包上传 这类学过的短语，不能等到第 6 步兜底
       才出现。混拼只算一次，下面第 6 步复用。 */
    ImeCandidate mx[32];
    int mx_n = 0;
    bool mx_ready = false;
    if (letters && in_letters >= 3) {
        mx_n = ime_query_mix(eng, input, 32, mx);
        mx_ready = true;
        for (int i = 0; i < mx_n && (int)merged.size() < max_results; ++i) {
            if (mx[i].is_user) push(mx[i]);
        }
    }

    /* 单字母预测：只敲一个字母时，用上文 bigram/搭配预测带这个声母的词。
       以前这里所有路径都返回 0（"m" 不是一个完整音节，切不出词）。
       取该字母打头的候选（滤掉 M3/3D 这类纯 ASCII 噪音），
       按 词频 + 上下文 + 最近用词 排序。

       两条硬规矩，都是为了「一个字母定不了音节」这件事：
       1) 不收用户词。用户词权重是按完整拼音键累计的（选过两次就 10 万+），
          挪到单字母上就成了绝对霸权：学过 dongsitong→董思佟，打 d 就永远
          先出「董」「董思佟」，把「的/地/得」全压下去，怎么重选都翻不了身。
          所以单字直接取自词典候选块，不经过会合并用户词的 ime_query——
          否则用户学过 de→的 之后，「的」反而会被当成用户词从池子里剔掉。
       2) 单字排在词前面。一字母时用户要的多半是常用字（d→的、m→们），
          而词典里多字词的权重普遍比单字高（董事长 605 > 的 535），纯按词频
          会变成词霸榜。单字加 0.5 的量级（约 3 倍）压过词频差，
          字内部仍严格按词频，所以不会把「董」这种中频字顶上来。 */
    if (letters && in_letters == 1) {
        auto cit = eng->letter_cache.find(in);
        if (cit == eng->letter_cache.end()) {
            std::vector<std::pair<std::string, float>> list;
            std::unordered_map<std::string, float> best;   /* 多音字只留最高权重 */
            auto keep = [&best](const char* w, uint16_t len, float wt) {
                bool has_han = false;
                for (uint16_t i = 0; i < len; ++i) {
                    if ((unsigned char)w[i] >= 0xE0) { has_han = true; break; }
                }
                if (!has_han) return;
                std::string word(w, len);
                auto it = best.find(word);
                if (it == best.end() || wt > it->second) best[word] = wt;
            };

            /* 单字：把该字母能开的所有音节逐个从词典里取一遍。
               d 的单字权重最低只剩 271，靠「前缀前 N 条」截断会漏掉一半。 */
            std::vector<std::string> syls;
            ExpandPartialSyllable(in, syls);
            for (const auto& s : syls) {
                uint64_t off = 0;
                if (!eng->fst.exact(s, &off)) continue;
                eng->cand.for_each(off, [&](const char* w, uint16_t len, float wt) {
                    int wc = 0;
                    for (uint16_t i = 0; i < len; ++i) {
                        if (((unsigned char)w[i] & 0xC0) != 0x80) ++wc;
                    }
                    if (wc == 1) keep(w, len, wt);
                });
            }

            /* 多字词：前缀里词频最高的一批，同样排除用户词（董思佟 这类
               长键补全靠它自己的全拼，不该在单字母里抢位置）。 */
            std::vector<ImeCandidate> raw(1024);
            const int rn = ime_query(eng, input, IME_QUERY_PREFIX, 0,
                                     (int)raw.size(), raw.data());
            int words = 0;
            for (int i = 0; i < rn && words < 200; ++i) {
                if (raw[(size_t)i].is_user) continue;
                int wc = 0;
                for (const char* p = raw[(size_t)i].word; *p; ++p) {
                    if (((unsigned char)*p & 0xC0) != 0x80) ++wc;
                }
                if (wc < 2) continue;
                keep(raw[(size_t)i].word, (uint16_t)std::strlen(raw[(size_t)i].word),
                     raw[(size_t)i].weight);
                ++words;
            }

            list.reserve(best.size());
            for (auto& kv : best) list.emplace_back(kv.first, kv.second);
            cit = eng->letter_cache.emplace(in, std::move(list)).first;
        }
        struct SR { const std::string* w; float weight; float score; };
        std::vector<SR> ranked;
        ranked.reserve(cit->second.size());
        for (const auto& it : cit->second) {
            const float w = it.second > 1.0f ? it.second : 1.0f;
            float score = std::log10(w + 1.0f);
            int wc = 0;
            for (char c : it.first) {
                if (((unsigned char)c & 0xC0) != 0x80) ++wc;
            }
            if (wc == 1) score += 0.5f;   /* 单字母先给字，见上面第 2 条 */
            if (!eng->last_word.empty()) {
                score += ContextBonus(eng, eng->last_word, it.first);
            }
            for (const auto& r : eng->recent_words) {
                if (r == it.first) { score += 0.35f; break; }
            }
            ranked.push_back(SR{ &it.first, it.second, score });
        }
        std::stable_sort(ranked.begin(), ranked.end(),
            [](const SR& a, const SR& b) { return a.score > b.score; });
        int n = 0;
        for (const auto& s : ranked) {
            if (n >= max_results) break;
            ImeCandidate c{};
            std::strncpy(c.word, s.w->c_str(), sizeof(c.word) - 1);
            c.weight = s.weight;
            c.is_user = 0;
            c.pinyin_len = in_letters;   /* 选中吃掉这个字母 */
            if (!seen.insert(c.word).second) continue;
            merged.push_back(c);
            ++n;
        }
        for (int i = 0; i < n; ++i) out[i] = merged[(size_t)i];
        return n;
    }

    /* 6.4) 整串不是单音节时英文置顶：英文词库恰好收录整串时，英文候选
       直接排最前。两种情形：
       ① 整串不是合法拼音切分（bug/code/github）——中文源只能靠纠正/
          模糊凑候选，用户要的大多就是那个英文词本身（实测 bug：旧版
          64 个名额全被中文占满，一个英文都看不到）；
       ② 整串是多音节拼音（meeting=mei+ting）——中文解读通常很弱
          （没听/梅婷），用户打完整英文词要的就是那个词（实测 meeting
          排 #11，每页 9 个刚好被挤到第二页）。
       单音节串不触发（tan/bin/fan/ai——eng.bin 确实收录了这几个）：
       打这些的用户要的是 谈/宾/反/爱 这类汉字，中文优先不变。
       只置顶整串精确命中；前缀补全（cod→code）留给 6.5 的尾部顺位。
       启用清单同样管这里：enabled.txt 存在且没列 'english' 时跳过。
       注意先 pro.ensure_fresh 再查 IsEnabled——清单是刚写的，不刷新
       状态会拿上一次查询的旧值，取消勾选后第一次查询不生效。 */
    if (letters) {
        eng->pro.ensure_fresh();
        const bool single_syllable =
            SyllableIndex::IsSyllable(in, 0, in.size());
        if (in_letters >= 2 && !single_syllable &&
            eng->pro.IsEnabled("english")) {
            eng->english.ensure_fresh();
            if (eng->english.ready()) {
                ImeCandidate eg[8];
                const int en = eng->english.query(in.c_str(), 8, eg);
                for (int i = 0; i < en; ++i) {
                    /* 只置顶整串精确命中；前缀补全（cod→code/codes）
                       留给 6.5 的尾部顺位，不抢中文的位置。 */
                    if (in == eg[i].word) push(eg[i]);
                }
            }
        }
    }

    /* 先算词组：它知道"整串是否被一个词吃完"，决定后面整句候选要不要让位。
       lajixiang 的整句解码会给出 垃圾+想 这类两段拼接（词库里根本没有这个
       词），而整串恰好是「垃圾箱」的完整拼音——这时候拼接串摆前面就是错的。
       yingwd 反过来：词组只给 鹦鹉(-6) 这种前缀扩展，英伟达要靠声母整句给，
       所以不能一刀切把整句一律压到词组后面。 */
    std::vector<ImeCandidate> ph((size_t)max_results);
    const int pn = ime_query_phrase(eng, input, max_results, ph.data());
    const bool whole_word = pn > 0 && ph[0].pinyin_len > 0 &&
                            ph[0].pinyin_len == in_letters;
    /* 词组已经给了多字词（正常全拼句子/半成品输入，如 我不知道…）：
       长串再跑深度纠错既慢（相邻音节/补字母重解 6-8ms）又会把
       "我不知道他在想是"这类硬凑句顶到前面，所以长串只在词组连多字词
       都没有时才纠错；短串（damoxng 漏字母、fenghangling 漏 u）保留
       深度纠错，代价只有几十微秒到 1ms。 */
    bool phrase_multiword = false;
    for (int i = 0; i < pn; ++i) {
        if (ph[(size_t)i].pinyin_len > 0 &&
            Utf8CharCount(ph[(size_t)i].word) >= 2) {
            phrase_multiword = true;
            break;
        }
    }

    /* 1) 整串被一个词吃完：它就是答案，先放它 */
    if (whole_word) {
        for (int i = 0; i < pn; ++i) push(ph[(size_t)i]);
    }
    /* 2) 纠正候选站哪边，取决于"整串音节拼出来的句子可不可信"：
       - fenghangling → 风行|鸰：只有单字拼成的句子，说明这几个音节
         本身不可信，距离 1 的纠正词（凤凰岭）才是用户想要的，排最前；
       - bizhiqian → 比|之前：能拼出带多字词的句子，就是精确命中，
         纠正词（不值钱）只能排在它后面。
       带缩写尾巴的混打不算打错——yingwd 是英伟达、ceshyl 是测试用例，
       纠错（鹦鹉/测试）留在后面的词组里，不抢前面。
       声母串（dbsc）本来就没有全音节单位，进不来。 */
    /* 模糊纠正与切词彻底解耦：只要没有任何候选能把整串拼音吃完
       （包括单字），就直接对整串做编辑距离 1 的纠正。
       haijeyia / dhixian 这种切不动的串、fenghangling 漏字母都走同一条路。
       有真实词候选时不纠正：yingwd → 英伟达、jiefj → 解放军、
       fenghl → 风火轮 是整词缩写/混拼，不能让"鹦鹉/姐夫/缝合"抢位。 */
    bool covered = false;
    for (int i = 0; i < pn; ++i) {
        if (ph[(size_t)i].pinyin_len == in_letters) { covered = true; break; }
    }
    bool real_word = false;
    if (letters && !covered) {
        /* 只有"缩写形态"（含不完整音节，如 yingwd / jiefj / fenghl）才看
           缩写整词与混拼；全拼漏字母（fenghangling）不走这两条，否则
           mix 会把"凤凰岭"当普通候选排在整句后面。 */
        bool abbrev_form = false;
        std::vector<std::string> units;
        if (SplitUnits(input, units)) {
            for (const auto& u : units) {
                if (!IsWholeSyllable(u)) { abbrev_form = true; break; }
            }
        }
        if (abbrev_form) {
            /* 长串（正常全拼句子打到一半、尾巴还是半音节）不做"整串
               等于一个缩写整词"的声母解码：DecodeInitials 是 O(n²) 的，
               长输入要 7ms+，而且这一步在下面 ime_query_abbrev_sentence
               还会再做一次；只对短缩写串做整词判定即可。 */
            std::vector<DecodedInitials> ic;
            if (in.size() <= 12 &&
                DecodeInitials(eng, input, 4, &ic) && !ic.empty() &&
                ic[0].words.size() == 1) {
                real_word = true;   /* 声母串整词命中 */
            }
            if (!real_word) {
                ImeCandidate mx[4];
                if (ime_query_mix(eng, input, 4, mx) > 0) {
                    real_word = true;   /* 混拼命中的一定是整词 */
                }
            }
        }
    }
    const bool do_correct = letters && !covered && !real_word;

    /* 整句只解一次：既用于输出，也用于判断上面那条"可不可信"。
       P4 调参结论：DP 放宽后 n-best 召回 76.6→81.2%，但默认只把前 4 条
       整句放进 unified，增量基本全被丢在候选窗外面；提到 16 条才拿到
       top-1 +1.5pp / top-5 +5.1pp（997 句评测）。 */
    static const int kUnifiedSents = []() {
        const char* v = std::getenv("DAPENG_UNIFIED_SENTS");
        int n = (v && *v) ? std::atoi(v) : 16;
        if (n < 1) n = 1;
        if (n > 16) n = 16;
        return n;
    }();
    /* 实际允许进入最终候选的整句条数（≤ kUnifiedSents）。给纠错/声母
       整句/词组/混拼/模糊补齐留槽位；typo 评测里 16 条整句全占满会把
       它们在 5~16 名的位置挤光（top-5 12.0→8.9%），需要预留。 */
    static const int kUnifiedSentOut = []() {
        const char* v = std::getenv("DAPENG_UNIFIED_SENT_OUT");
        int n = (v && *v) ? std::atoi(v) : 10;
        if (n < 1) n = 1;
        if (n > 16) n = 16;
        return n;
    }();
    /* 备选切分实验开关：默认关。开时在默认整句候选之外补入「把合法整音节
       拆成两音节」的读法（如 woyaoxian → 我/要/西安），一并交给 3.9 模型重排。 */
    static const bool kAltSplit = []() {
        const char* v = std::getenv("DAPENG_ALT_SPLIT");
        return v && *v && std::strcmp(v, "0") != 0;
    }();

    std::vector<DecodedSentence> sents;
    bool sent_credible = false;
    if (letters) {
        std::vector<DecodedSentence> paths;
        if (DecodeSentence(eng, in, max_results + 4, &paths)) {
            if (kAltSplit) AltSplitSentences(eng, in, paths);
            /* 备选切分并入后按原整句分降序重排（模型重排前保持 PMI 序，
               让近分翻盘/纠错/低分门槛看到的是有序候选）。 */
            if (kAltSplit && paths.size() > 1) {
                std::stable_sort(paths.begin(), paths.end(),
                                 [](const DecodedSentence& a, const DecodedSentence& b) {
                                     return a.score > b.score;
                                 });
            }
            for (const auto& c : paths) {
                std::string joined;
                for (const auto& w : c.words) joined += w;
                if (Utf8CharCount(joined) < 3) continue;   /* 两个字不叫句子 */
                if (sents.empty()) {
                    for (const auto& w : c.words) {
                        if (Utf8CharCount(w) >= 2) { sent_credible = true; break; }
                    }
                }
                sents.push_back(c);
                if ((int)sents.size() >= kUnifiedSents) break;
            }
        }
    }
    /* 分数咬得很紧的整句读法，按词内字级搭配紧密度打破平手：
       打模型/大模型 都是「X + 模型」，单字「打」(402.9) 只比「大」(402.4)
       高 0.5，但 大→模 有搭配证据、打→模 没有。只动近分的一小段，
       不改变明显更优的读法。

       词频悬殊守卫（永远对的优先）：紧密度翻盘只允许发生在词典词频
       接近的读法之间。yiqichiha 的「一起吃哈」与「一起吃虾」总分只差
       0.003，但 哈 的词典词频(3.79) 是 虾(2.70，虾蟆的 há 音) 的 12 倍
       ——打对了的精确读法必须永远压过低频读法，哪怕后者搭配更紧密。
       差值超过 guard(log10 单位，约 3 倍词频) 时翻盘一票否决；
       打/大 词频几乎相同(差 ~0.005)，翻盘照常生效。 */
    if (sents.size() > 1) {
        const float tie = 0.05f;
        const float guard = 0.5f;
        for (size_t i = 0; i + 1 < sents.size();) {
            size_t j = i + 1;
            while (j < sents.size() && sents[i].score - sents[j].score <= tie) {
                ++j;
            }
            if (j - i > 1) {
                /* 比较器带条件否决、不是严格弱序，std::sort 遇到非法
                   比较器行为未定义；组内最多 4 条，插入排序线性且安全。 */
                for (size_t a = i + 1; a < j; ++a) {
                    DecodedSentence cur = sents[a];
                    size_t b = a;
                    while (b > i) {
                        const DecodedSentence& prev = sents[b - 1];
                        bool cur_first;   /* cur 是否应插到 prev 前面 */
                        if (cur.dict - prev.dict > guard) {
                            cur_first = true;     /* cur 词频明显更高，词典说了算 */
                        } else if (prev.dict - cur.dict > guard) {
                            cur_first = false;    /* prev 词频明显更高，否决翻盘 */
                        } else {
                            std::string wa, wb;
                            for (const auto& w : cur.words) wa += w;
                            for (const auto& w : prev.words) wb += w;
                            cur_first = WordTightness(eng, wa) >
                                        WordTightness(eng, wb);
                        }
                        if (!cur_first) break;
                        sents[b] = prev;
                        --b;
                    }
                    sents[b] = cur;
                }
            }
            i = j;
        }
    }

    /* 4.4) 整句嵌英文候选 + 置顶决策。英文不靠权重置顶——旧权重门
       （mes[0].weight > best_sent+0.5）会被 song/long 这类「恰好也是英文词的
       高频拼音」钻空子（songyishouge 的 song一手个 顶掉 送一首歌）。
       这里分两种情况：
       - sents 空（整串含非拼音英文如 load，DecodeSentence 整串解码失败）：
         混排是唯一的句级候选，直接置顶（必须在 do_correct 之前 push，否则
         纠错候选会挤到前面）；
       - sents 非空：交给 3.95 在整句神经重排之后仲裁（那时 sents[0] 才是
         模型最佳句，比较才准确），此处不定排位。
       mes/mn/mixed_early 留在函数作用域，3.95 仲裁、4.5 兜底时复用。 */
    ImeCandidate mes[3];
    int mn = 0;
    bool mixed_early = false;
    if (letters) {
        eng->pro.ensure_fresh();
        if (eng->pro.IsEnabled("english")) {
            eng->english.ensure_fresh();
            if (eng->english.ready()) {
                mn = MixedEnglishSentenceCandidates(eng, in, 3, mes);
            }
        }
    }
    if (mn > 0 && sents.empty()) {
        for (int i = 0; i < mn; ++i) push(mes[i]);
        mixed_early = true;
    }

    /* 整句不可信（全由单字拼成）时，模糊 top5 排最前；
       整句可信时让到整句后面，避免把正确拼音（mohusousuo → 模糊搜索）
       用变体垃圾（没和搜索）盖住。 */
    if (do_correct && !sent_credible &&
        (!phrase_multiword || in.size() <= 12)) {
        ImeCandidate fx[5];
        const int n = ime_query_correct(eng, input, 5, fx);
        /* 纠正候选只有明显优于原输入整句才排前。否则合法全拼会被相邻键
           误纠正：dongsitong 想打「东四通」，纠正把 tong→yong 变成「东四用」，
           分数没更高却盖住了原输入整句。

           纠正候选的 weight 有两个来源、尺度不同，直接比会出大事：
           - 相邻音节/补字母路径：整句解码分（PMI 尺度，约 ±5），与
             sents 分数同尺度，0.25 门槛即设计本意；
           - 模糊路径（FuzzyProgressive）：词典原始权重（100*log10(词频)，
             常见 100~700）。拿它跟整句分（±5）直接比，任何模糊纠正都
             「恒胜」——干净全拼 aiwanbuwan（爱玩不玩，整句分 -1.7）会被
             d=1 邻键 你玩不玩（原始权重 102）顶到第一位。
           原始权重先折算回 log10(词频) 尺度再比；整句分含单字罚/段成本，
           可信读法和低频词的字频差可以很小，log 尺度上「明显优于」要给
           4.0 的门槛（按两类实案校准：垃圾整句 -3.4 vs 真纠正 凤凰岭 2.8，
           差 6.2 该让位；可信单字读法 -1.7 vs 低频纠正 你玩不玩 1.0，
           差 2.7 不该让位）。折算失败的纠正不会被丢弃——词组阶段的
           整串纠正（ime_query_phrase）还会把它们排在整句之后给出。 */
        for (int i = 0; i < n; ++i) {
            float fx_score = fx[i].weight;
            float margin = 0.25f;
            if (fx_score > 20.0f) {   /* >20 必为原始权重量级（PMI 分达不到） */
                if (fx_score > 100000.0f) {
                    fx_score = 4.30f + (fx_score - 100000.0f) / 100.0f;
                } else if (fx_score > 10000.0f) {
                    fx_score = (fx_score - 10000.0f) / 100.0f;
                } else {
                    fx_score /= 100.0f;
                }
                margin = 4.0f;
            }
            if (sents.empty() || fx_score > sents[0].score + margin) {
                push(fx[i]);
            }
        }
    }
    /* 3) 声母整句：整串恰好被一个词吃完时由 core 直接置顶
       缩写末尾是"歧义声母"（mihss 的 ss = 搜索/损失/上升…）时，正确的
       短语未必是词频最高的那个，多取几条让人能选到（如「模糊搜索」）。 */
    if (letters) {
        ImeCandidate ab[8];
        const int n = ime_query_abbrev_sentence(eng, input, 8, ab);
        for (int i = 0; i < n; ++i) push(ab[i]);
    }
    /* 2.9) 输入本身不是合法音节、但离某个音节只差一个相邻键（shsng→shang）：
       候选不足 10 个时，把纠正后的词和单字补在后面，
       否则可能只剩几个生僻的整句缩写词可选。候选已经够多就别掺噪音。 */
    if (letters && !IsWholeSyllable(in) && merged.size() < 10 && in.size() >= 4) {
        std::vector<std::pair<std::string, int>> alts;
        NeighborSyllables(in, alts);
        std::stable_sort(alts.begin(), alts.end(),
                [](const std::pair<std::string, int>& a,
                   const std::pair<std::string, int>& b) {
                    return a.second < b.second;
                });
        int budget = 3;
        for (const auto& alt : alts) {
            if (alt.second > 3 || budget-- <= 0) break;
            ImeCandidate o[16];
            const int n = ime_query(eng, alt.first.c_str(), IME_QUERY_PREFIX, 0, 16, o);
            for (int i = 0; i < n; ++i) {
                o[i].pinyin_len = in_letters;   /* 选中吃掉整串输入 */
                push(o[i]);
            }
        }
    }
    /* 3.5) 句尾单键错纠正：句尾虚词（了/的/吗/呢/吧…）常被按成相邻键，
       精确整句只能拼出不自然的结尾（我要吃饭可）。把最后一个音节换成
       相邻键变体再整句解码，若上下文得分（DecodeSentence 的字频/词频 +
       bigram）明显更高，就给出纠错句。不硬编码任何虚词，
       正误只由句子自身的上下文打分决定。

       纠错永远是兜底：拼音能精确解出整句时（用户打对了），纠错候选
       只排在精确整句之后，绝不插到前面——yiqichiha 打的是「一起吃哈」，
       句尾纠错把 ha 当 ma 的错键给出「一起吃嘛」，置顶就是拿兜底行为
       盖用户打对的字。 */
    ImeCandidate tail_fix{};
    bool has_tail_fix = false;
    if (letters && sent_credible && !whole_word && !sents.empty() &&
        Utf8CharCount(sents[0].words.back()) == 1) {
        /* 只有精确整句末尾是"孤零零一个单字"时才怀疑句尾错键；
           末尾已经是 时刻/万科 这类完整词就别动（这时刻 不该变 这时了）。 */
        std::vector<std::string> units;
        if (SplitUnits(in, units) && units.size() >= 2 && units.size() <= 8) {
            bool whole_ok = true;
            for (const auto& u : units) {
                if (!IsWholeSyllable(u)) { whole_ok = false; break; }
            }
            if (whole_ok) {
                const std::string& last = units.back();
                std::vector<std::pair<std::string, int>> alts;
                NeighborSyllables(last, alts);
                const float exact_score = sents[0].score;
                std::string best_word;
                float best_score = -1e9f;
                int budget = 12;
                for (const auto& alt : alts) {
                    if (alt.second > 3) continue;   /* 只认相邻键的一键错 */
                    if (budget-- <= 0) break;
                    std::string v;
                    for (size_t i = 0; i < units.size(); ++i)
                        v += (i + 1 == units.size() ? alt.first : units[i]);
                    std::vector<DecodedSentence> paths;
                    if (!DecodeSentence(eng, v, 1, &paths) || paths.empty()) {
                        continue;
                    }
                    std::string joined;
                    for (const auto& w : paths[0].words) joined += w;
                    if (Utf8CharCount(joined) < 3) continue;
                    if (joined.size() >= sizeof(out[0].word)) continue;
                    const float s = paths[0].score - 0.05f * (float)alt.second;
                    if (s > best_score) { best_score = s; best_word = joined; }
                }
                /* 纠正后必须是一个"自然句子"（score 转正）才敢替换句尾。
                   否则「东四同」会被字频更高的「用」顶成「东四用」——两者
                   都是不自然的单字拼凑，纯字频差 0.6 就触发，用户没打错
                   却被改了字。 */
                if (!best_word.empty() && best_score > exact_score + 0.25f &&
                    best_score > 0.0f) {
                    std::strncpy(tail_fix.word, best_word.c_str(),
                                 sizeof(tail_fix.word) - 1);
                    tail_fix.word[sizeof(tail_fix.word) - 1] = '\0';
                    tail_fix.weight = best_score;
                    tail_fix.is_user = 0;
                    tail_fix.pinyin_len = in_letters;   /* 选中吃掉整串输入 */
                    has_tail_fix = true;
                }
            }
        }
    }
    /* 3.9) 端侧神经重排：字级因果 LM 给整句候选重新打分，模型分主导
       排序（带词频悬殊守卫，见文件上方 NeuralRerankSentences）。
       放在句尾纠错判定之后：纠错/可信度永远基于重排前的精确整句 PMI
       分数（exact_score 与 PMI 同尺度，混入模型分就会错标度），重排只
       影响整句候选的展示顺序，不动其它候选源，也不动 merged 优先级。
       重排器缺失（模型文件不在/加载失败）时静默跳过。

       whole_word（整串被词典词吃完）时跳过：置顶候选已定，整句只是次级
       候选，此时同步跑重排（两次 ONNX 前向）只为次级候选的顺序徒增延迟。
       次级候选保持 PMI 原序，置顶候选不受影响。 */
    if (letters && !whole_word) NeuralRerankSentences(eng, sents);
    /* 3.95) 混排 vs 整句的模型仲裁（sents 非空的场合，4.4 未直接置顶）。
       整句已经神经重排，sents[0] 是模型最佳句；把混排候选与它一起交给字级
       LM 打分（同上下文 ctx_cache 命中，只多一次 step2 前向）：模型选中混排
       才置顶（push 到整句前），否则混排留在整句之后（4.5 兜底）。实测
       songyishouge 模型选 送一首歌（压过 song一手个）、zhegerenhaomean 选
       这个人好mean、nilaishareyixia 选 你来share一下。重排器缺失时不置顶
       （保守降级：宁可英文不抢位，也不让权重门误伤中文）。 */
    if (mn > 0 && !mixed_early && !sents.empty() && eng->reranker) {
        std::vector<std::string> texts;
        texts.reserve((size_t)mn + 1);
        std::string best_sent_text;
        for (const auto& w : sents[0].words) best_sent_text += w;
        texts.push_back(best_sent_text);                 /* [0] 模型最佳整句 */
        for (int i = 0; i < mn; ++i)                     /* [1..] 混排候选 */
            texts.push_back(mes[i].word);
        std::vector<float> ms;
        if (NeuralRerankScore(eng->reranker, RerankContextOf(eng), texts, ms)) {
            int best = 0;
            for (size_t i = 1; i < ms.size(); ++i)
                if (ms[i] > ms[static_cast<size_t>(best)]) best = static_cast<int>(i);
            mixed_early = (best >= 1);
        }
        if (mixed_early) {
            for (int i = 0; i < mn; ++i) push(mes[i]);
        }
    }
    /* 4) 整句组句 */
    {
        int sent_out = kUnifiedSentOut < kUnifiedSents ? kUnifiedSentOut
                                                       : kUnifiedSents;
        /* 最优整句分低到 -0.5 以下，多半是被错键读音拼出来的垃圾整句
           （typo 场景的「恭喜虹吸」-2.46 这类）：整句只留 4 条，把第 5
           名往后还给整串纠正/词组，否则纠错结果被 16 条整句挤出候选窗
           （typo top-5 12.0→8.9%）。正常全拼整句分普遍在 0 上下，
           几乎不触发，实测 full top-1 不变、top-5 -0.4pp。 */
        const float kLowSentScore = -0.50f;
        const int kLowSentOut = 4;
        if (!sents.empty() && sents[0].score < kLowSentScore &&
            sent_out > kLowSentOut) {
            sent_out = kLowSentOut;
        }
        std::vector<ImeCandidate> sn((size_t)sent_out);
        const int n = FormatSentenceCandidates(sents, in_letters, sent_out, sn.data());
        for (int i = 0; i < n; ++i) push(sn[i]);
        /* 4.5) 整句嵌英文兜底：3.95 模型仲裁未置顶混排的场合，混排候选
           排在整句之后，如 womenhenmang 的「women很忙」。模型选中混排的
           已在 3.95 提前置顶，这里跳过（mixed_early）。 */
        if (mn > 0 && !mixed_early) {
            for (int i = 0; i < mn; ++i) push(mes[i]);
        }
    }
    /* 3.5 的纠错句在这里兜底入列：精确整句在前，纠错句紧跟其后。
       真打错了的用户在第二三位就能选到纠正句，打对了的用户不被打扰。 */
    if (has_tail_fix) push(tail_fix);
    /* 5) 没有整词覆盖时才轮到词组（yingwd / pingpq 这类靠前缀扩展的输入） */
    if (!whole_word) {
        for (int i = 0; i < pn; ++i) push(ph[(size_t)i]);
    }
    /* 6) 混拼兜底（前缀全拼 + 后缀声母） */
    if (letters) {
        if (!mx_ready) {
            mx_n = ime_query_mix(eng, input, 32, mx);
            mx_ready = true;
        }
        for (int i = 0; i < mx_n; ++i) push(mx[i]);
    }

    /* 6.5) 英文候选源（与词典同目录的 eng.bin）：纯英文输入给英文候选。
       排在所有中文源之后——中英文同屏时中文优先（中文模式默认）；
       code / github 这类纯英文输入中文源全部落空，由英文顶上。
       ensure_fresh 每次查询核对一次文件：新下载好的 eng.bin 即时生效，
       不用重启输入法；文件被删则立即停用。
       启用清单同样管英文词库：pro/enabled.txt 存在且没列 'english' 时
       英文候选停用（设置页的勾选框写的就是这份清单）；清单不存在 =
       默认启用。 */
    if (letters) {
        eng->pro.ensure_fresh();
        if (eng->pro.IsEnabled("english")) {
            eng->english.ensure_fresh();
            if (eng->english.ready()) {
                ImeCandidate eg[12];
                const int en = eng->english.query(in.c_str(), 12, eg);
                for (int i = 0; i < en; ++i) push(eg[i]);
            }
        }
    }

    /* 7) 候选仍不足 10 个、且整串不是词典里的键：用整串编辑距离 1→2→3 的
       模糊结果补齐（含单字），超过 64 个候选词就停止加深，排序后取前 64。
       替换/插入/删除都算距离 1：shsng、shng 都能找回 shang。
       整串本身就是词条（neng→能）时不掺模糊结果，避免"完美命中还乱补"。
       「不足 10 个」只数中文候选：第 6.5 步的英文候选不占这个名额——
       混输时十来条英文就能把总数顶过 10，把真正缺的中文编辑距离
       模糊整个禁掉；下面的补齐上限同理只数中文，否则英文在场时
       一条都补不进。 */
    /* 整句已经可信（能切出多字词、读起来像正常句子）时，缺的候选由整句/
       词组/缩写去补，不再对整串跑编辑距离 1-3 的全库模糊——正常长句和
       打了一半的拼音就是因为这条 1→3 递进把单键耗时推到 15-40ms。
       只有"整句不可信"的畸形/打错串才补模糊，并且按长度限制最大距离：
       长串整串差 2-3 个字母的模糊命中价值很低，代价却随长度和距离暴涨。 */
    auto cjk_count = [&merged]() {
        int n = 0;
        for (const auto& c : merged) {
            for (const char* p = c.word; *p; ++p) {
                if ((unsigned char)*p >= 0x80) { ++n; break; }
            }
        }
        return n;
    };
    if (letters && cjk_count() < 10 && in.size() >= 4 && !sent_credible) {
        uint64_t off = 0;
        bool exact_hit = false;
        if (eng->fst.exact(in, &off)) {
            eng->cand.for_each(off, [&](const char*, uint16_t, float) {
                exact_hit = true;
            });
        }
        if (!exact_hit) {
        /* 用上文 bigram/搭配给模糊候选打分，并决定"要不要补"：
           有上文时，最好的模糊候选若明显不如现有候选贴合上下文，就不掺。 */
        auto ctx_score = [&](const std::string& w, float wt) {
            float s = std::log10((wt > 1.0f ? wt : 1.0f) + 1.0f);
            if (!eng->last_word.empty()) s += ContextBonus(eng, eng->last_word, w);
            return s;
        };
        /* 与 IME_QUERY_FUZZY 同一套策略：1→2→3 递进、>64 停止加深、排序后截 64 */
        const int fuzzy_edit = in.size() <= 6 ? 3 : (in.size() <= 10 ? 2 : 1);
        std::vector<FuzzyPick> fp;
        FuzzyProgressive(eng, in, fuzzy_edit, &fp);
        struct FP { std::string w; float wt; int dist; int kc; float score; };
        std::vector<FP> picks;
        picks.reserve(fp.size());
        for (const auto& p : fp) {
            picks.push_back(FP{ p.word, p.weight, p.dist, p.key_cost,
                                ctx_score(p.word, p.weight) });
        }
        std::stable_sort(picks.begin(), picks.end(),
                [](const FP& a, const FP& b) {
                    if (a.score != b.score) return a.score > b.score;
                    if (a.dist != b.dist) return a.dist < b.dist;
                    return a.kc < b.kc;
                });
        float best_existing = -1e9f;
        for (const auto& c : merged) {
            best_existing = std::max(best_existing, ctx_score(c.word, c.weight));
        }
        const bool context_ok = eng->last_word.empty() || picks.empty() ||
                picks[0].score >= best_existing - 0.25f;
        if (context_ok) {
            for (const auto& p : picks) {
                /* 同上门槛只数中文；每 push 一条重数一次（push 可能拒收重复/脏数据） */
                if (cjk_count() >= 10) break;
                ImeCandidate c{};
                std::strncpy(c.word, p.w.c_str(), sizeof(c.word) - 1);
                c.weight = p.wt;
                c.is_user = 0;
                c.pinyin_len = in_letters;   /* 选中吃掉整串输入 */
                push(c);
            }
        }
        }
    }

    const int n = (int)merged.size();
    for (int i = 0; i < n; ++i) out[i] = merged[(size_t)i];
    return n;
}


static int QueryCorrect(ImeEngine* eng, const char* input,
                        int max_results, ImeCandidate* out, bool deep) {
    if (!eng || !input || !out || max_results <= 0) return 0;
    const std::string py(input);
    if (py.size() < 4 || py.size() > 32) return 0;
    for (char c : py) {
        if (c < 'a' || c > 'z') return 0;
    }

    /* 整串已经是词典里的键（词或字都有）：没打错，纠正只会添乱 */
    uint64_t exact_off = 0;
    if (eng->fst.exact(py, &exact_off)) {
        bool has_any = false;
        eng->cand.for_each(exact_off, [&](const char*, uint16_t, float) {
            has_any = true;
        });
        if (has_any) return 0;
    }

    /* 不切音节：整串只跑编辑距离 1。纠正跟"候选模糊补齐"不是一回事：
       这里一旦放宽到 2/3，像 shng→事故、mihss→迷糊 这种"多差两个键也凑得出"
       的整词会先被收进 picked，把下面"补字母还原大模型""相邻音节还原模糊
       搜索"这些更准的整句路径挡掉，还会塞进 unified 挤掉用户真正想要的词。
       深层模糊只在候选窗（ime_query FUZZY / unified 第 7 步）里补，不在这里
       抢整句纠正的位置。只收多字词——单字命中（ni → 你）没有纠正价值，
       还会挤掉正在输入的正常候选。 */
    struct Pick { std::string word; float weight; int dist; int key_cost; };
    std::vector<Pick> picked;
    std::vector<FuzzyPick> fp;
    FuzzyProgressive(eng, py, 1, &fp);
    for (const auto& p : fp) {
        int chars = 0;
        for (char ch : p.word) {
            if (((unsigned char)ch & 0xC0) != 0x80) ++chars;
        }
        if (chars < 2) continue;
        picked.push_back(Pick{ p.word, p.weight, p.dist, p.key_cost });
    }
    /* 整词模糊查不到短语："模糊|搜索"在词典里是两条词，mohusousuo
       不是任何单词条的键。回到音节层：每个音节允许改一个字母，
       拼回去交给整句解码，得到"模糊搜索"这类短语。
       只在整串 fuzzy 无命中且音节全合法时做，变体数封顶防慢。 */
    if (picked.empty() && deep) {
        std::vector<std::string> units;
        if (SplitUnits(py, units) && units.size() >= 2 && units.size() <= 6) {
            bool whole_ok = true;
            for (const auto& u : units) {
                if (!IsWholeSyllable(u)) { whole_ok = false; break; }
            }
            if (whole_ok) {
                int budget = 32;
                std::unordered_set<std::string> seen_word;
                for (size_t i = 0; i < units.size() && budget > 0; ++i) {
                    std::vector<std::pair<std::string, int>> alts;
                    NeighborSyllables(units[i], alts);
                    for (const auto& alt : alts) {
                        if (budget-- <= 0) break;
                        std::string v;
                        for (size_t j = 0; j < units.size(); ++j) {
                            v += (j == i ? alt.first : units[j]);
                        }
                        std::vector<DecodedSentence> paths;
                        if (!DecodeSentence(eng, v, 2, &paths)) continue;
                        for (const auto& p : paths) {
                            std::string joined;
                            for (const auto& w : p.words) joined += w;
                            if (Utf8CharCount(joined) < 2) continue;
                            if (!seen_word.insert(joined).second) continue;
                            picked.push_back(Pick{ joined, p.score, 1, alt.second });
                        }
                    }
                }
            }
        }
    }
    /* 漏打一个字母：某个音节拼不完整（damoxng 的 xng = xing）时，
       往这个音节里补一个字母凑成合法音节，再整句解码。
       大模型 不是词库里的单词条（damoxing 在 fst 里没有键），
       整串 fst.fuzzy 和按音节改键都找不到它，只能靠补字母还原。 */
    if (picked.empty() && deep) {
        std::vector<std::string> units;
        if (SplitUnits(py, units) && units.size() >= 2 && units.size() <= 8) {
            int bad = -1, bad_count = 0;
            for (size_t i = 0; i < units.size(); ++i) {
                if (!IsWholeSyllable(units[i])) { bad = (int)i; ++bad_count; }
            }
            /* 只补"较完整的一个残音节"，单个字母的尾巴多半是还没打完 */
            if (bad_count == 1 && units[(size_t)bad].size() >= 2) {
                const std::string u = units[(size_t)bad];
                std::unordered_set<std::string> seen_word;
                int budget = 64;
                for (size_t pos = 0; pos <= u.size() && budget > 0; ++pos) {
                    for (char ch = 'a'; ch <= 'z' && budget > 0; ++ch) {
                        std::string w = u.substr(0, pos) + ch + u.substr(pos);
                        if (!IsWholeSyllable(w)) continue;
                        --budget;
                        std::string v;
                        for (size_t j = 0; j < units.size(); ++j) {
                            v += ((int)j == bad ? w : units[j]);
                        }
                        std::vector<DecodedSentence> paths;
                        if (!DecodeSentence(eng, v, 2, &paths)) continue;
                        for (const auto& p : paths) {
                            std::string joined;
                            for (const auto& w2 : p.words) joined += w2;
                            if (Utf8CharCount(joined) < 2) continue;
                            if (!seen_word.insert(joined).second) continue;
                            /* 同样分数下，词内字级搭配更紧的读法优先
                               （大模型 的 大→模 比 打→模 有搭配证据）。 */
                            picked.push_back(Pick{ joined,
                                p.score + 0.4f * WordTightness(eng, joined),
                                1, 1 });
                        }
                    }
                }
            }
        }
    }
    if (picked.empty()) return 0;

    /* 编辑距离近的优先；同距离按键位距离排序（左右 1、上下 2），
       最后才比词频。同词只留最强的一条。 */
    std::sort(picked.begin(), picked.end(), [](const Pick& a, const Pick& b) {
        if (a.dist != b.dist) return a.dist < b.dist;
        if (a.key_cost != b.key_cost) return a.key_cost < b.key_cost;
        if (a.weight != b.weight) return a.weight > b.weight;
        return a.word < b.word;
    });
    std::unordered_set<std::string> seen;
    int n = 0;
    for (const auto& p : picked) {
        if (n >= max_results) break;
        if (!seen.insert(p.word).second) continue;
        size_t len = std::min(p.word.size(), sizeof(out[n].word) - 1);
        std::memcpy(out[n].word, p.word.data(), len);
        out[n].word[len] = '\0';
        out[n].weight = p.weight;
        out[n].is_user = 0;
        /* 纠正命中是"整词"：选中后吃掉整串输入。
           负数标记：拼音对不上（用户本来打错了），不能拿它学词——
           否则 fenghangling → 凤凰岭 会写进词库，下次打错时把纠正结果
           当成"这个词的拼音"置顶，越错越深。 */
        out[n].pinyin_len = -(int)py.size();
        ++n;
    }
    return n;
}

IME_API int ime_query_correct(ImeEngine* eng, const char* input,
                              int max_results, ImeCandidate* out) {
    return QueryCorrect(eng, input, max_results, out, true);
}

}  // extern "C"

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

/* ------------------------------------------------------------------ */
/* 九宫格（T9）：2..9 的数字键序列 → 中文候选                           */
/* ------------------------------------------------------------------ */

/* 一个数字键上的字母，与 ime::T9LetterToDigit 互为逆映射 */
static const char* const kT9KeyLetters[] = {
    "", "", "abc", "def", "ghi", "jkl", "mno", "pqrs", "tuv", "wxyz"
};

/* 权重尺度的归一。
 *
 * 查询层给字典里的"精确命中"加了 +10000 的置顶常数，用户词再加 +100000，
 * 只有前缀扩展出来的词是裸的 log10(词频)×100。九宫格打 "7464" 时，
 * ping 的字是"精确命中"（10000+379），而 pingguo 方向的"苹果"是前缀扩展
 * （只有 350 左右）——不抹掉常数，苹果永远排在"请"后面，等于长词全废。
 * 这里把两种常数都抹平，只留 log10 词频这一项同尺度比较。
 *
 * 用户词（≥100000）故意不动：用户自己学的就是要置顶。 */
static float T9Score(float w) {
    if (w >= 100000.0f) return w;
    if (w >= 10000.0f) return (w - 10000.0f) / 100.0f;
    return w / 100.0f;
}

IME_API int ime_query_t9(ImeEngine* eng, const char* digits,
                         int max_results, ImeCandidate* out) {
    if (!eng || !digits || !out || max_results <= 0) return 0;
    if (!ime::T9IsDigitString(digits)) return 0;

    /* 同一个词可能被多条读音路径命中（pian 与 pi|an 拼出来是同一个串，
       但"片"只在单音节下有，"平安"要靠 ping|an），按词去重取最高分。
       syl 记下这个候选第一次被哪条读法命中：单音节读法里的单字才是用户
       真正在选的那一批，多音节读法里的单字（si|ni→四）该沉下去。 */
    struct T9Hit {
        std::string word;
        float weight;
        int syl;
    };
    std::vector<T9Hit> hits;
    std::unordered_map<std::string, size_t> index;
    ImeCandidate buf[32];

    auto merge = [&](const ImeCandidate* arr, int n, int syl) {
        for (int i = 0; i < n; ++i) {
            if (arr[i].word[0] == '\0') continue;
            if (!CandUtf8Valid(arr[i].word)) continue;
            if (!(arr[i].weight == arr[i].weight)) continue;   /* NaN */
            const float w = T9Score(arr[i].weight);
            std::string word(arr[i].word);
            auto it = index.find(word);
            if (it == index.end()) {
                index.emplace(word, hits.size());
                hits.push_back(T9Hit{std::move(word), w, syl});
                continue;
            }
            T9Hit& h = hits[it->second];
            if (w > h.weight) h.weight = w;
            if (syl < h.syl) h.syl = syl;   /* 单音节读法更可信 */
        }
    };

    /* 第一层：用户用这串数字学过词。用户词库的键可以是任意串，数字键与
       拼音键天然不冲突（拼音键只含字母）。
       这里直接走 trie 的 Exact，不经 ime_query——后者的键校验只认真拼音，
       会把数字键当废条目过滤掉，学过的词就永远读不回来。

       权重要单独给，不能套 user_boost：那个函数的"选过一次 = 中频词"
       是按全键盘语义定的（打得快、容易手滑）。九宫格的键就是用户按下的
       整串数字、一次只出少量候选，选中的映射已经是强证据，再用 10200
       折算下去会落到普通词频（log 3~6）之下，等于白学。这里给 8.0
       起步（相当于词频一亿），多选一次再加，保证下次重打排第一。
       计数吃时间衰减（UserEffectiveCount，与全键盘路径一致）：8.0 起步是
       "学过即强证据"的语义、保留，但衰减作用在计数贡献上——久不用的词
       不会靠当年攒的次数永远霸着九宫格第一位。
       syl=0：用户学过就是最强的证据，不吃单字罚。 */
    {
        std::vector<ime::UserHit> uh;
        eng->user.Exact(digits, uh);
        for (const ime::UserHit& h : uh) {
            if (h.word.empty() || !CandUtf8Valid(h.word.c_str())) continue;
            const float w = 8.0f +
                std::log10(1.0f + UserEffectiveCount(h.count, h.last_day));
            auto it = index.find(h.word);
            if (it == index.end()) {
                index.emplace(h.word, hits.size());
                hits.push_back(T9Hit{h.word, w, 0});
            } else if (w > hits[it->second].weight) {
                hits[it->second].weight = w;
            }
        }
    }

    /* 第二层：把数字串展开成所有合法拼音串，逐个走前缀查询。
       一次数字串常有多种读法（7426 = qian|pian|shan|shao），全都要摆出来，
       否则想打"少"的人永远选不到；长词也靠前缀查询带出来。 */
    std::vector<std::string> pys;
    ime::T9Expand(digits, &pys, 32);
    const size_t width = std::strlen(digits);
    bool full_syllable = false;   /* 整串恰好是一个完整音节 */
    for (const std::string& py : pys) {
        char syls[32][32];
        const int sn = ime_split_syllables(py.c_str(), syls, 32);
        if (sn == 1 && py.size() == width) full_syllable = true;
        const int got = ime_query(eng, py.c_str(), IME_QUERY_PREFIX, 0, 32, buf);
        merge(buf, got, sn > 0 ? sn : 1);
    }

    /* 单键退化：按 7 想打 p/q/r/s，可拼音的单字母只有 a/e/o，切不出音节。
       这时按"敲了一个字母"处理，走全键盘那套单字母预测（含上下文加成）。 */
    if (pys.empty() && digits[1] == '\0') {
        const int d = digits[0] - '0';
        if (d >= 2 && d <= 9) {
            for (const char* p = kT9KeyLetters[d]; *p; ++p) {
                const char one[2] = {*p, '\0'};
                const int got = ime_query_unified(eng, one, 32, buf);
                merge(buf, got, 1);
            }
        }
    }

    if (hits.empty()) return 0;

    /* 单字的两个方向，取决于这串数字读不读得成一个完整音节：
     *
     * - 读得成（7464 = ping，7426 = qian|pian…）：用户按完就是想选这个音节
     *   里的字，手机输入法在这个位置上给的就是"平/评/瓶/凭"。单字抬 2.0
     *   （词频差本来就是 log 尺度，2.0 约两个数量级）才能跟"评论/评估"
     *   这些词正面竞争。
     * - 读不成（94664486 = zhong|guo）：用户要的是词，多音节读法切出来的
     *   零散单字（xi|mo→西）只会占位，压到 1.0 以下。 */
    std::vector<T9Hit> ranked;
    ranked.reserve(hits.size());
    for (T9Hit& h : hits) {
        float sc = h.weight;
        if (Utf8CharCount(h.word) == 1) {
            sc += (full_syllable && h.syl == 1) ? 2.0f : -1.0f;
        }
        ranked.push_back(T9Hit{h.word, sc, h.syl});
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const T9Hit& a, const T9Hit& b) {
                         return a.weight > b.weight;
                     });

    const int n = std::min(static_cast<int>(ranked.size()), max_results);
    const int consumed = static_cast<int>(std::strlen(digits));
    for (int i = 0; i < n; ++i) {
        std::memset(&out[i], 0, sizeof(ImeCandidate));
        std::snprintf(out[i].word, sizeof(out[i].word), "%s", ranked[i].word.c_str());
        out[i].weight = ranked[i].weight;
        out[i].is_user = 0;
        out[i].pinyin_len = consumed;   /* 一次吃掉整串数字 */
    }
    return n;
}

IME_API int ime_query_t9_pinyin(ImeEngine* eng, const char* digits,
                                const char* word, char* out, int cap) {
    if (!eng || !digits || !word || !word[0] || !out || cap <= 0) return 0;
    if (!ime::T9IsDigitString(digits)) return 0;

    std::vector<std::string> pys;
    ime::T9Expand(digits, &pys, 32);
    if (pys.empty()) return 0;

    ImeCandidate buf[32];
    auto copy_out = [&](const std::string& py) {
        const int len = static_cast<int>(
            std::min(py.size(), static_cast<size_t>(cap) - 1));
        std::memcpy(out, py.data(), static_cast<size_t>(len));
        out[len] = '\0';
        return len;
    };

    /* 先找精确键：用户打满整串（7464486 选"苹果"）时，真实键 pingguo
       就在展开结果里，学它才对，下次打简拼/全拼都能命中。 */
    for (const std::string& py : pys) {
        const int n = ime_query(eng, py.c_str(), IME_QUERY_EXACT, 0, 32, buf);
        for (int i = 0; i < n; ++i) {
            if (std::strcmp(buf[i].word, word) == 0) return copy_out(py);
        }
    }
    /* 退一步：候选是前缀扩展带出来的（打 7464 就选了"苹果"），拿不到完整键。
       这时只在这个前缀的音节数正好等于词字数时，才把它当简拼键学——
       用户词库要求"一键一音节对一字"，1 音节配 5 字词会被校验拒掉，
       学了也是废条目，还占用户词表。 */
    char syls[32][32];
    for (const std::string& py : pys) {
        const int sn = ime_split_syllables(py.c_str(), syls, 32);
        if (sn <= 0 || Utf8CharCount(std::string(word)) != sn) continue;
        const int n = ime_query(eng, py.c_str(), IME_QUERY_PREFIX, 0, 32, buf);
        for (int i = 0; i < n; ++i) {
            if (std::strcmp(buf[i].word, word) == 0) return copy_out(py);
        }
    }
    return 0;
}

}  // extern "C"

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

/* 单位是否是完整音节。SplitUnits 会把未打完的尾巴留成半音节
   （went → wen|t，hello → he|llo），这类单位不能直接当拼音键查。 */
bool IsWholeSyllable(const std::string& u) {
    static const std::unordered_set<std::string> kSet = [] {
        std::unordered_set<std::string> s;
        for (int i = 0; i < kImeSyllableCount; ++i) s.insert(kImeSyllables[i]);
        return s;
    }();
    return kSet.find(u) != kSet.end();
}

/* 拼音键 → 声母串：只在能整段切成完整音节时成立（dongsitong → dst）。
   混拼/半音节的用户键（fenghl、nh）本身不是全拼，转声母没有意义，返回空。 */
static std::string UserInitialsKey(const std::string& pinyin) {
    std::vector<std::string> units;
    if (!SplitUnits(pinyin, units)) return std::string();
    if (units.size() < 2 || units.size() > 20) return std::string();
    std::string key;
    key.reserve(units.size());
    for (const auto& u : units) {
        if (!IsWholeSyllable(u)) return std::string();
        key.push_back(u[0]);
    }
    return key;
}

const std::unordered_map<std::string,
    std::vector<std::pair<std::string, float>>>& UserInitials(ImeEngine* eng) {
    /* 跨天自动失效：缓存存的是构建时刻的衰减值，引擎长活（守护进程/
       Android 服务跑数天），不跨天刷新的话遗忘曲线停在构建那天。
       重建是懒触发的（当天首次简拼查询），每天最多一次全库扫描。 */
    const uint16_t today = (uint16_t)(std::time(nullptr) / 86400);
    if (!eng->user_initials_valid || eng->user_initials_day != today) {
        eng->user_initials.clear();
        std::vector<ime::UserHit> all;
        eng->user.Prefix("", all);
        for (const auto& h : all) {
            const std::string key = UserInitialsKey(h.pinyin);
            if (key.empty()) continue;
            int chars = 0;
            for (unsigned char c : h.word) {
                if ((c & 0xC0) != 0x80) ++chars;
            }
            /* 一个声母对应一个字：打 dst 只能吃掉 3 个字母，字数对不上会错位 */
            if (chars != (int)key.size()) continue;
            /* 存"时间衰减后的有效次数"而非原始次数：声母索引是缓存（学词才
               重建），查询侧 user_boost 直接吃它，久不用的词随时间淡出声母命中。 */
            eng->user_initials[key].emplace_back(h.word,
                                                 UserEffectiveCount(h.count, h.last_day));
        }
        eng->user_initials_valid = true;
        eng->user_initials_day = today;
    }
    return eng->user_initials;
}

/* 把所有以 partial 开头的完整音节列出来：t → ta/tai/tan/tang/tao/te/ti/... */
void ExpandPartialSyllable(const std::string& partial,
                                  std::vector<std::string>& out) {
    size_t n = partial.size();
    for (int i = 0; i < kImeSyllableCount; ++i) {
        const char* s = kImeSyllables[i];
        if (std::strncmp(s, partial.c_str(), n) == 0) out.push_back(s);
    }
}

/* 两个键位是否相邻（含元音互通）：打错一个键多是按到旁边或混元音。
   mi → mo（i/o 同排相邻）、dhixian → shixian（d/s 相邻）都算；
   mi → ji（m/j 隔很远）不算，避免变体整句乱飞。 */
static bool KeyAdjacent(char a, char b) {
    if (a == b) return false;
    const char* vowels = "aeiou";
    if (std::strchr(vowels, a) && std::strchr(vowels, b)) return true;
    static const char* kRows[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
    int ra = -1, ca = -1, rb = -1, cb = -1;
    for (int r = 0; r < 3; ++r) {
        for (int i = 0; kRows[r][i]; ++i) {
            if (kRows[r][i] == a) { ra = r; ca = i; }
            if (kRows[r][i] == b) { rb = r; cb = i; }
        }
    }
    if (ra < 0 || rb < 0) return false;
    if (ra == rb) return std::abs(ca - cb) == 1;
    if (std::abs(ra - rb) != 1) return false;
    return std::abs(ca - cb) <= 1;
}

/* 键盘上的距离代价：左右相邻 1，上下相邻 2，越远越大。
   编辑距离都是一时，用它决定谁排前面（j→k 比 j→a 优先）。 */
static int KeyDistance(char a, char b) {
    if (a == b) return 0;
    static const char* kRows[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
    int ra = -1, ca = -1, rb = -1, cb = -1;
    for (int r = 0; r < 3; ++r) {
        for (int i = 0; kRows[r][i]; ++i) {
            if (kRows[r][i] == a) { ra = r; ca = i; }
            if (kRows[r][i] == b) { rb = r; cb = i; }
        }
    }
    if (ra < 0 || rb < 0) return 6;
    const int dr = std::abs(ra - rb), dc = std::abs(ca - cb);
    if (dr == 0) return dc;
    if (dr == 1) return 2 + (dc > 1 ? dc - 1 : 0);
    return 2 * dr + dc - 1;
}

/* 整串纠正的按键代价：等长替换看两键距离，插入/删除算 1 */
static int KeyStrokeCost(const std::string& from, const std::string& to) {
    if (from.size() != to.size()) return 1;
    for (size_t i = 0; i < from.size(); ++i) {
        if (from[i] != to[i]) return KeyDistance(from[i], to[i]);
    }
    return 0;
}

/* 模糊搜索：按编辑距离 1→2→3 递进。每加深一档，先数"展开后有多少个不同的
   候选词"，超过 64 条立即停止加深；最终仍统一展开，按 距离→键盘远近→词频
   排序，再截前 64 条。 */
void FuzzyProgressive(ImeEngine* eng, const std::string& py, int max_edit,
                             std::vector<FuzzyPick>* out) {
    out->clear();
    const int ceil = std::max(0, std::min(max_edit, 3));
    std::vector<ime::QueryResult> hits;
    const int start = (ceil == 0) ? 0 : 1;
    for (int d = start; d <= ceil; ++d) {
        hits.clear();
        eng->fst.fuzzy(py, d, &hits);
        std::unordered_set<std::string> seen;
        bool over = false;
        for (const auto& h : hits) {
            eng->cand.for_each(h.value, [&](const char* w, uint16_t len, float) {
                if (over) return;
                seen.emplace(w, len);
                if (seen.size() > 64) over = true;
            });
            if (over) break;
        }
        if (over) break;
    }
    if (hits.empty()) return;

    std::unordered_map<std::string, FuzzyPick> best;
    for (const auto& h : hits) {
        const int kc = KeyStrokeCost(py, h.key);
        eng->cand.for_each(h.value, [&](const char* w, uint16_t len, float wt) {
            std::string ws(w, len);
            auto it = best.find(ws);
            if (it == best.end()) {
                best.emplace(ws, FuzzyPick{ ws, wt, h.edit_dist, kc });
            } else if (h.edit_dist < it->second.dist ||
                       (h.edit_dist == it->second.dist && kc < it->second.key_cost)) {
                it->second = FuzzyPick{ ws, wt, h.edit_dist, kc };
            }
        });
    }
    out->reserve(best.size());
    for (auto& kv : best) out->push_back(std::move(kv.second));
    std::stable_sort(out->begin(), out->end(),
            [](const FuzzyPick& a, const FuzzyPick& b) {
                if (a.dist != b.dist) return a.dist < b.dist;
                if (a.key_cost != b.key_cost) return a.key_cost < b.key_cost;
                return a.weight > b.weight;
            });
    if (out->size() > 64) out->resize(64);
}

/* 与 s 等长、且只差一个相邻键的合法音节，带键盘代价 */
void NeighborSyllables(const std::string& s,
                              std::vector<std::pair<std::string, int>>& out) {
    for (int i = 0; i < kImeSyllableCount; ++i) {
        const std::string t(kImeSyllables[i]);
        if (t.size() != s.size()) continue;
        int diff = -1;
        bool ok = true;
        for (size_t k = 0; k < t.size(); ++k) {
            if (t[k] == s[k]) continue;
            if (diff >= 0) { ok = false; break; }
            diff = (int)k;
        }
        if (!ok || diff < 0) continue;
        if (!KeyAdjacent(s[(size_t)diff], t[(size_t)diff])) continue;
        out.push_back(std::make_pair(
                t, KeyDistance(s[(size_t)diff], t[(size_t)diff])));
    }
}

int Utf8CharCount(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;   /* 只数 UTF-8 首字节 */
    }
    return n;
}

}  // extern "C"

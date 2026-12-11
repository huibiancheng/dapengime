#include "ime_t9.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include "ime_syllables.h"

namespace ime {

char T9LetterToDigit(char c) {
    switch (c) {
        case 'a': case 'b': case 'c': return '2';
        case 'd': case 'e': case 'f': return '3';
        case 'g': case 'h': case 'i': return '4';
        case 'j': case 'k': case 'l': return '5';
        case 'm': case 'n': case 'o': return '6';
        case 'p': case 'q': case 'r': case 's': return '7';
        case 't': case 'u': case 'v': return '8';
        case 'w': case 'x': case 'y': case 'z': return '9';
        default: return 0;
    }
}

int T9DigitsOfSyllable(const char* syl, char* out, int cap) {
    if (!syl || !out || cap <= 0) return 0;
    int n = 0;
    for (const char* p = syl; *p; ++p) {
        const char d = T9LetterToDigit(*p);
        if (d == 0) return 0;
        if (n >= cap - 1) return 0;
        out[n++] = d;
    }
    if (n >= cap) return 0;
    out[n] = '\0';
    return n;
}

bool T9IsDigitString(const char* s) {
    if (!s) return false;
    const size_t n = std::strlen(s);
    if (n == 0 || n > 24) return false;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '2' || s[i] > '9') return false;
    }
    return true;
}

namespace {

/* 数字串 → 音节列表。398 个音节只建一次表：展开一个六位数字串要查几十次，
 * 每次重扫全表就是白烧 CPU。 */
struct T9SyllableIndex {
    std::unordered_map<std::string, std::vector<const char*>> by_digits;

    T9SyllableIndex() {
        by_digits.reserve((size_t)kImeSyllableCount * 2);
        char d[8];
        for (int i = 0; i < kImeSyllableCount; ++i) {
            const char* s = kImeSyllables[i];
            const int n = T9DigitsOfSyllable(s, d, (int)sizeof(d));
            if (n <= 0) continue;
            by_digits[std::string(d, (size_t)n)].push_back(s);
        }
    }
};

const T9SyllableIndex& T9Index() {
    static const T9SyllableIndex idx;   /* C++11 起局部 static 初始化线程安全 */
    return idx;
}

/* 每层的状态上限。六位数字最多六层，512 × 8 个短串，内存与时间都可控。
 *
 * 容量不能太小：八位数字（zhongguo=94664486）的中间层会同时进来
 * xi|mo、xin|o、xiong 等几百种读法，容量小到把 zhong 这条主路径挤掉，
 * "打 94664486 出不来中国"就成了硬伤。层内还会去重，半路合并的
 * 同一条拼音串只留一份，实际占用远小于上限。 */
const int kLayerCap = 512;

struct Partial {
    std::string pinyin;
    int syllables;
};

}  // namespace

int T9Expand(const char* digits, std::vector<std::string>* out, int max_out) {
    if (!out) return 0;
    out->clear();
    if (max_out <= 0) return 0;
    if (!T9IsDigitString(digits)) return 0;

    const int n = static_cast<int>(std::strlen(digits));
    const T9SyllableIndex& idx = T9Index();
    std::vector<std::vector<Partial>> layers(static_cast<size_t>(n) + 1);
    layers[0].push_back(Partial{"", 0});

    for (int pos = 0; pos < n; ++pos) {
        if (layers[static_cast<size_t>(pos)].empty()) continue;
        /* 拷一份再遍历：目标层与源层不是同一个，但引用在 vector 扩容时会失效 */
        const std::vector<Partial> cur = layers[static_cast<size_t>(pos)];
        for (const Partial& base : cur) {
            /* 音节最长 6 个字母（zhuang / chuang），数字串也最多 6 位 */
            for (int len = 1; len <= 6 && pos + len <= n; ++len) {
                const std::string key(digits + pos, static_cast<size_t>(len));
                auto it = idx.by_digits.find(key);
                if (it == idx.by_digits.end()) continue;
                std::vector<Partial>& dst = layers[static_cast<size_t>(pos + len)];
                for (const char* syl : it->second) {
                    if (static_cast<int>(dst.size()) >= kLayerCap) break;
                    const std::string joined = base.pinyin + syl;
                    /* 层内去重：xi|mo 与 xim|o 这类不同切分可能拼出同一个串，
                       重复会让候选栏出现同名候选，还白占容量。 */
                    bool dup = false;
                    for (const Partial& d : dst) {
                        if (d.pinyin == joined) { dup = true; break; }
                    }
                    if (dup) continue;
                    dst.push_back(Partial{joined, base.syllables + 1});
                }
            }
        }
    }

    std::vector<Partial>& full = layers[static_cast<size_t>(n)];
    if (full.empty()) return 0;
    /* 音节数少的在前：单音节读法（pian）通常就是用户要的词，
       两音节（pi|an）留给需要长词的人往下翻。 */
    std::stable_sort(full.begin(), full.end(),
                     [](const Partial& a, const Partial& b) {
                         return a.syllables < b.syllables;
                     });

    const int limit = std::min(static_cast<int>(full.size()), max_out);
    out->reserve(static_cast<size_t>(limit));
    for (int i = 0; i < limit; ++i) {
        out->push_back(full[static_cast<size_t>(i)].pinyin);
    }
    return limit;
}

int T9SyllablesOfDigits(const char* digits, const char** out, int max_out) {
    if (!T9IsDigitString(digits)) return 0;
    const T9SyllableIndex& idx = T9Index();
    auto it = idx.by_digits.find(digits);
    if (it == idx.by_digits.end()) return 0;
    int n = static_cast<int>(it->second.size());
    if (out && max_out > 0) {
        n = std::min(n, max_out);
        for (int i = 0; i < n; ++i) out[i] = it->second[static_cast<size_t>(i)];
    }
    return n;
}

}  // namespace ime

#ifndef IME_INTERNAL_H
#define IME_INTERNAL_H

/* 内部共享头：ime_core.cpp 拆分为多个编译单元后，表类、引擎结构体与
 * 跨文件辅助函数统一在此声明。不属于对外 ABI；对外接口仍以
 * core/include/ 下的公开头文件为准。 */

#include "ime_core.h"
#include "ime_emoji.h"
#include "ime_english.h"
#include "ime_filemap.h"
#include "ime_fst.h"
#include "ime_pro.h"
#include "ime_syllables.h"
#include "ime_user_trie.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern std::string g_last_error;

void set_error(const char* msg);

/* 纯小写 a-z 词判定：英文候选「只上屏不学词」的统一判据。
 * ime_query_unified 源头的负号标记、ime_learn /
 * ime_learn_abbrev_sentence 的学词入口闸门、ImeSession 选词层
 * 共用这一个定义。android/java、C++ 这类带符号的 ASCII 词条
 * 不算英文词（允许学）。 */
inline bool IsPureLowerEnglish(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (c < 'a' || c > 'z') return false;
    }
    return true;
}

/* 用户词时间衰减：有效次数 = 原始次数 * 0.5^(距上次使用天数 / 半衰期)。
   久不用的词有效次数指数衰减，避免旧学习长期置顶——工业级输入法的
   "遗忘曲线"。last_day==0（旧库没记过使用日）按"今天用过"处理（age=0），
   不惩罚；时钟回拨导致 last_day>today 也按 age=0 兜底。
   半衰期 60 天：一次误学/旧词约两个月不用就衰减一半，半年多基本淡出。 */
inline float UserEffectiveCount(float count, uint16_t last_day) {
    if (count <= 0.0f) return 0.0f;
    float age = 0.0f;
    if (last_day != 0) {
        const uint32_t today = (uint32_t)(std::time(nullptr) / 86400);
        if (today > last_day) age = (float)(today - last_day);
    }
    /* 0.5^(age/60) == exp(-age * ln2 / 60)；ln2 ≈ 0.6931471805599453 */
    return count * std::exp(-age * 0.6931471805599453f / 60.0f);
}

/* ------------------------------------------------------------------ */
/* 候选表：纯二进制，全部用相对偏移                                     */
/*                                                                     */
/* 布局 v3（magic 'CAN3'，当前）:                                       */
/*   [u32 magic][u32 count][u32 off_bytes(3 或 4)]                      */
/*   [offsets: count x off_bytes]  每项=该拼音候选块在文件内的字节偏移   */
/*   ... 候选块 ...                                                     */
/*   候选块: [u8 n]（n==255 时后跟 u32 真实条数）                        */
/*   n x { [u8 len]（255 时后跟 u32 真实长度）, word bytes,             */
/*         [u16 weight] = round(weight * 32) }                          */
/*                                                                     */
/* 布局 v2（magic 'CAND'，旧文件兼容）:                                 */
/*   [u32 magic][u32 count][u32 offsets[count]]                         */
/*   候选块: [u32 n] + n x { [u16 len][bytes][f32 weight] }             */
/* ------------------------------------------------------------------ */

static const uint32_t kCandMagic = 0x444E4143u;     // 'CAND' v2
static const uint32_t kCandMagicV3 = 0x334E4143u;   // 'CAN3'
static const float kCandWeightScale = 32.0f;        // v3 权重定点倍数

struct CandEntry {
    std::string word;
    float weight;
};

class CandTable {
public:
    bool open(const char* path);

    /* 零分配遍历候选块：直接给出指向 mmap 的 (字节指针, 长度) 与权重。
     * 模糊查询一次要挖几千个块，若每块都构造 vector<CandEntry> + 每条候选
     * 都拷贝一个 std::string，光分配就占掉大半耗时。回调形式把这一步降到
     * 只有指针算术，词字节的生命周期与引擎相同，可以放心用 string_view 引用。
     * 返回 false 表示偏移非法（调用者无需关心部分块）。 */
    template <class F>
    void for_each(uint64_t offset, F&& fn) const {
        if (!mapped_ || offset >= size_) return;
        const char* base = (const char*)mapped_;
        const char* end = base + size_;
        if (base + offset + 4 > end) return;
        const char* q = base + offset;
        uint32_t n = 0;
        if (v3_) {
            n = (uint8_t)*q++;
            if (n == 255) {
                if (q + 4 > end) return;
                std::memcpy(&n, q, 4);
                q += 4;
            }
        } else {
            std::memcpy(&n, q, 4);
            q += 4;
        }
        if (n > 10000) return;
        for (uint32_t i = 0; i < n; ++i) {
            uint16_t len = 0;
            float w = 0.0f;
            if (v3_) {
                if (q + 1 > end) return;
                uint32_t l = (uint8_t)*q++;
                if (l == 255) {
                    if (q + 4 > end) return;
                    std::memcpy(&l, q, 4);
                    q += 4;
                }
                if (l > 65535 || q + l + 2 > end) return;
                len = (uint16_t)l;
                uint16_t wq = 0;
                std::memcpy(&wq, q + l, 2);
                w = (float)wq / kCandWeightScale;
            } else {
                if (q + 2 > end) return;
                std::memcpy(&len, q, 2);
                q += 2;
                if (q + len + 4 > end) return;
                std::memcpy(&w, q + len, 4);
            }
            fn(q, len, w);
            q += len + (v3_ ? 2 : 4);
        }
    }

    /* v3 简拼索引回指用：按块内序号取第 ordinal 条候选的词指针/权重。
     * 不构造 std::string，指针直接指向 mmap。 */
    bool entry_at(uint64_t offset, uint32_t ordinal, const char** w,
                  uint16_t* wlen, float* wt) const {
        if (!mapped_ || offset >= size_) return false;
        const char* base = (const char*)mapped_;
        const char* end = base + size_;
        const char* q = base + offset;
        if (q + 1 > end) return false;
        uint32_t n = 0;
        if (v3_) {
            n = (uint8_t)*q++;
            if (n == 255) {
                if (q + 4 > end) return false;
                std::memcpy(&n, q, 4);
                q += 4;
            }
        } else {
            if (q + 4 > end) return false;
            std::memcpy(&n, q, 4);
            q += 4;
        }
        if (ordinal >= n || n > 10000) return false;
        for (uint32_t i = 0; i <= ordinal; ++i) {
            uint16_t len = 0;
            float fw = 0.0f;
            if (v3_) {
                if (q + 1 > end) return false;
                uint32_t l = (uint8_t)*q++;
                if (l == 255) {
                    if (q + 4 > end) return false;
                    std::memcpy(&l, q, 4);
                    q += 4;
                }
                if (l > 65535 || q + l + 2 > end) return false;
                len = (uint16_t)l;
                uint16_t wq = 0;
                std::memcpy(&wq, q + l, 2);
                fw = (float)wq / kCandWeightScale;
            } else {
                if (q + 2 > end) return false;
                std::memcpy(&len, q, 2);
                q += 2;
                if (q + len + 4 > end) return false;
                std::memcpy(&fw, q + len, 4);
            }
            if (i == ordinal) {
                *w = q;
                *wlen = len;
                *wt = fw;
                return true;
            }
            q += len + (v3_ ? 2 : 4);
        }
        return false;
    }

    ~CandTable() = default;

private:
    uint64_t offset_at(uint32_t i) const {
        if (!v3_) return offsets_[i];
        const uint8_t* p = (const uint8_t*)offsets3_ + (size_t)i * off_bytes_;
        uint32_t v = p[0] | ((uint32_t)p[1] << 8);
        if (off_bytes_ == 4) v |= (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        else v |= (uint32_t)p[2] << 16;
        return v;
    }

    const void* mapped_ = nullptr;
    size_t size_ = 0;
    ime::MappedFile map_;   /* 只读映射，析构自动解除 */
    bool v3_ = false;
    uint32_t count_ = 0;
    uint32_t off_bytes_ = 4;
    const uint32_t* offsets_ = nullptr;
    const void* offsets3_ = nullptr;
};

/* ------------------------------------------------------------------ */
/* 简拼索引：声母串 -> 词（nh -> 你好），由 tools/build_abbrev.py 生成    */
/*                                                                     */
/* 布局 v3（magic 'ABB3'，当前）:                                       */
/*   [u32 magic][u32 count][u32 off_bytes(3/4)]                         */
/*   [offsets: count x off_bytes]  按 key 字典序，指向块起始             */
/*   块: [u8 keylen][key][u8 n]（n==255 后跟 u32）                       */
/*      n x { [u32 ref], [u16 weight] }                                 */
/*      ref = (拼音 key 下标 << 8) | 候选块内序号；拼音和词都回查        */
/*      keys.bin / candidates.bin（构建时已验证 100% 可回指），权重按     */
/*      round(w*32) 定点保存（abbrev 重算过排序分，与候选表权重不同）。   */
/*                                                                     */
/* 旧布局 v2（magic 'ABB2'）:                                           */
/*   [u32 magic][u32 count][u32 offsets[count]]                         */
/*   块: [u16 keylen][key][u32 n]                                       */
/*      n x {u16 wlen, word, f32 weight, u16 pylen, py}                 */
/* 旧布局 v1（magic 'ABBR'）: 同 v2 但没有 pylen/py 字段。               */
/* ------------------------------------------------------------------ */

static const uint32_t kAbbrevMagic = 0x52424241u;    // 'ABBR' v1：候选无拼音
static const uint32_t kAbbrevMagicV2 = 0x32424241u;  // 'ABB2' v2：候选带连写拼音
static const uint32_t kAbbrevMagicV3 = 0x33424241u;  // 'ABB3' v3：候选回指 candidates/keys

class AbbrevTable {
public:
    bool open(const char* path);
    /* v3 需要靠它们把 ref 还原成 (词, 拼音, 权重)；旧布局用不到 */
    void attach(const ime::FstReader* fst, const CandTable* cand) {
        fst_ = fst;
        cand_ = cand;
    }
    /* 返回词条块偏移（指向候选条数 n），没找到返回 false */
    bool find(const std::string& key, uint64_t* out_offset) const;
    bool valid() const { return base_ != nullptr && count_ > 0; }
    /* py/pylen 是该候选的完整连写拼音；v1 索引没有这个字段时为 nullptr/0 */
    template <class F>
    void for_each(uint64_t offset, F&& fn) const {
        const char* base = (const char*)base_;
        const char* end = base + size_;
        if (base + offset >= end) return;
        const char* q = base + offset;
        if (v3_) {
            if (!fst_ || !cand_) return;
            if (q + 1 > end) return;
            uint32_t n = (uint8_t)*q++;
            if (n == 255) {
                if (q + 4 > end) return;
                std::memcpy(&n, q, 4);
                q += 4;
            }
            if (n > 10000) return;
            char pybuf[256];
            for (uint32_t i = 0; i < n; ++i) {
                if (q + 6 > end) return;
                uint32_t ref = 0;
                uint16_t wq = 0;
                std::memcpy(&ref, q, 4);
                std::memcpy(&wq, q + 4, 2);
                q += 6;
                uint16_t pylen = 0;
                uint64_t cand_off = 0;
                if (!fst_->key_at_buffer(ref >> 8, pybuf, sizeof(pybuf),
                                         &pylen, &cand_off)) {
                    continue;
                }
                const char* wptr = nullptr;
                uint16_t wlen = 0;
                float dummy = 0.0f;
                if (!cand_->entry_at(cand_off, ref & 0xFFu, &wptr, &wlen, &dummy)) {
                    continue;
                }
                fn(wptr, wlen, (float)wq / kCandWeightScale, pybuf, pylen);
            }
            return;
        }
        if (base + offset + 4 > end) return;
        uint32_t n = 0;
        std::memcpy(&n, q, 4);
        if (n > 10000) return;
        q += 4;
        for (uint32_t i = 0; i < n; ++i) {
            if (q + 2 > end) return;
            uint16_t len = 0;
            std::memcpy(&len, q, 2);
            q += 2;
            if (q + len + 4 > end) return;
            float w = 0.0f;
            std::memcpy(&w, q + len, 4);
            const char* word = q;
            q += len + 4;

            const char* py = nullptr;
            uint16_t pylen = 0;
            if (has_py_) {
                if (q + 2 > end) return;
                std::memcpy(&pylen, q, 2);
                q += 2;
                if (q + pylen > end) return;
                py = q;
                q += pylen;
            }
            fn(word, len, w, py, pylen);
        }
    }
    ~AbbrevTable() = default;

private:
    const char* key_at(uint32_t i, uint16_t* len) const;
    uint64_t offset_at(uint32_t i) const {
        if (!v3_) return offsets_[i];
        const uint8_t* p = (const uint8_t*)offsets3_ + (size_t)i * off_bytes_;
        uint32_t v = p[0] | ((uint32_t)p[1] << 8);
        if (off_bytes_ == 4) v |= (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        else v |= (uint32_t)p[2] << 16;
        return v;
    }

    const void* base_ = nullptr;
    size_t size_ = 0;
    ime::MappedFile map_;   /* 只读映射，析构自动解除 */
    bool has_py_ = false;    /* v2 起每个候选带拼音 */
    bool v3_ = false;
    uint32_t count_ = 0;
    uint32_t off_bytes_ = 4;
    const uint32_t* offsets_ = nullptr;
    const void* offsets3_ = nullptr;
    const ime::FstReader* fst_ = nullptr;
    const CandTable* cand_ = nullptr;
};

/* ------------------------------------------------------------------ */
/* 字级搭配种子：bigram_seed.bin（构建期排序好的定长记录，启动 mmap）    */
/*                                                                     */
/* 布局：[u32 magic 'BIGS'][u32 version][u32 count]                     */
/*       [entry x count]  entry = {u32 a, u32 b, f32 count}，按 (a,b) 排序 */
/* a/b 是 UTF-8 单字的 Unicode 码点；CJK 全在 BMP 内。                   */
/* ------------------------------------------------------------------ */

static const uint32_t kSeedBiMagic = 0x53474942u;  // 'BIGS'
static const uint32_t kSeedBiVersion = 1u;

struct SeedBiEntry {
    uint32_t a;
    uint32_t b;
    float    count;
};

class SeedBigram {
public:
    bool open(const char* path) {
        if (!map_.Open(path)) return false;
        base_ = map_.data();
        size_ = map_.size();
        if (size_ < 12) return false;
        const uint32_t* head = (const uint32_t*)base_;
        if (head[0] != kSeedBiMagic || head[1] != kSeedBiVersion) return false;
        uint32_t n = head[2];
        if (size_ < 12 + (size_t)n * sizeof(SeedBiEntry)) return false;
        count_ = n;
        entries_ = (const SeedBiEntry*)((const char*)base_ + 12);
        return true;
    }

    bool valid() const { return entries_ != nullptr && count_ > 0; }

    bool lookup(uint32_t a, uint32_t b, float* out) const {
        if (!valid()) return false;
        uint32_t lo = 0, hi = count_;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            const SeedBiEntry& e = entries_[mid];
            bool less = (e.a < a) || (e.a == a && e.b < b);
            if (less) lo = mid + 1; else hi = mid;
        }
        if (lo >= count_) return false;
        const SeedBiEntry& e = entries_[lo];
        if (e.a != a || e.b != b) return false;
        if (out) *out = e.count;
        return true;
    }

    ~SeedBigram() = default;

private:
    const void*          base_ = nullptr;
    size_t               size_ = 0;
    ime::MappedFile      map_;   /* 只读映射，析构自动解除 */
    const SeedBiEntry*   entries_ = nullptr;
    uint32_t             count_ = 0;
};

/* ------------------------------------------------------------------ */
/* 词级搭配表：word_bigram.bin / word_trigram.bin（语料统计，启动 mmap） */
/*                                                                     */
/* 布局：[u32 magic][u32 version][u32 count]                            */
/*       version=2（当前紧凑格式）:                                     */
/*       [entry x count]  entry = {u8 hash[6], u16 score}，按 48 位 hash 升序 */
/*       score = round(分数 * 8192)；hash 取 FNV-1a64 低 48 位（实测无碰撞） */
/*       version=1（旧格式）: {u64 hash, f32 score}，共 12 字节            */
/* bigram  hash = FNV-1a64(a + '\x01' + b)，magic 'WDBG'                */
/* trigram hash = FNV-1a64(a + '\x01' + b + '\x01' + c)，magic 'WDTG'   */
/* 两者同款格式，用同一个类打开；score 是次数收缩后的 PMI，只收正值。    */
/* ------------------------------------------------------------------ */

static const uint32_t kWordBiMagic = 0x47424457u;  // 'WDBG'
static const uint32_t kWordTriMagic = 0x47544457u; // 'WDTG'
static const uint32_t kWordUniMagic = 0x494E5557u; // 'WUNI'：词频 unigram
static const uint32_t kWordBiVersionLegacy = 1u;
static const uint32_t kWordBiVersion = 2u;         // 6 字节 hash48 + u16 量化分数
static const size_t kWordBiEntrySizeV1 = 12;
static const size_t kWordBiEntrySizeV2 = 8;
static const uint64_t kWordBiHashMask = (1ull << 48) - 1;
static const float kWordBiScoreScale = 8192.0f;

class WordBigram {
public:
    static uint64_t hash_pair(const std::string& a, const std::string& b) {
        uint64_t h = 14695981039346656037ull;
        for (unsigned char c : a) { h ^= c; h *= 1099511628211ull; }
        h ^= 0x01u; h *= 1099511628211ull;
        for (unsigned char c : b) { h ^= c; h *= 1099511628211ull; }
        return h;
    }

    /* 词频 unigram：hash = FNV-1a64(词 UTF-8)，score = log10(出现次数)。 */
    static uint64_t hash_word(const std::string& w) {
        uint64_t h = 14695981039346656037ull;
        for (unsigned char c : w) { h ^= c; h *= 1099511628211ull; }
        return h;
    }

    static uint64_t hash_triple(const std::string& a, const std::string& b,
                                const std::string& c) {
        uint64_t h = hash_pair(a, b);
        h ^= 0x01u; h *= 1099511628211ull;
        for (unsigned char ch : c) { h ^= ch; h *= 1099511628211ull; }
        return h;
    }

    bool open(const char* path, uint32_t magic = kWordBiMagic,
              bool with_bloom = false) {
        if (!map_.Open(path)) return false;
        base_ = map_.data();
        size_ = map_.size();
        if (size_ < 12) return false;
        const uint32_t* head = (const uint32_t*)base_;
        if (head[0] != magic) return false;
        uint32_t ver = head[1];
        if (ver != kWordBiVersionLegacy && ver != kWordBiVersion) return false;
        uint32_t n = head[2];
        const size_t esz = (ver == kWordBiVersion) ? kWordBiEntrySizeV2
                                                   : kWordBiEntrySizeV1;
        if (size_ < 12 + (size_t)n * esz) return false;
        version_ = ver;
        count_ = n;
        /* 词级搭配是整句 DP 的热路径：每个 (前驱词,当前词) 都要查一次，
           而绝大多数词对没有搭配（miss）。600k 条记录的二分查找每次约
           20 次随机访存，直接拖慢整句解码。对 v2 表建一个 1MB 的 Bloom
           位图，用条目里已有的 hash48 置位/探针；不命中直接返回 false，
           命中再走原二分（结果逐位不变，只是省掉 ~98% 的无效二分）。 */
        if (with_bloom && version_ == kWordBiVersion && count_ > 0) {
            BuildBloom();
        }
        return true;
    }

    bool valid() const { return base_ != nullptr && count_ > 0; }

    bool lookup(const std::string& a, const std::string& b, float* out) const {
        if (!valid() || a.empty() || b.empty()) return false;
        return find(hash_pair(a, b), out);
    }

    bool lookup_word(const std::string& w, float* out) const {
        if (!valid() || w.empty()) return false;
        return find(hash_word(w), out);
    }

    /* 三元组：只看前两个词 + 当前词，用于 n-best 重排（不进 DP） */
    bool lookup(const std::string& a, const std::string& b, const std::string& c,
                float* out) const {
        if (!valid() || a.empty() || b.empty() || c.empty()) return false;
        return find(hash_triple(a, b, c), out);
    }

    ~WordBigram() = default;

private:
    void BuildBloom() {
        size_t bits = 1;
        const size_t target = (size_t)count_ * 8;
        while (bits < target) bits <<= 1;
        if (bits < 1024) bits = 1024;
        bloom_.assign(bits / 64, 0);
        bloom_mask_ = (uint32_t)(bits - 1);
        bloom_shift_ = 0;
        for (size_t b = bits; b > 1; b >>= 1) ++bloom_shift_;
        const char* base = (const char*)base_ + 12;
        for (uint32_t i = 0; i < count_; ++i) {
            uint64_t w = 0;
            std::memcpy(&w, base + (size_t)i * kWordBiEntrySizeV2, 8);
            SetBloom(w & kWordBiHashMask);
        }
    }

    void SetBloom(uint64_t key) {
        const uint32_t b1 = (uint32_t)(key & bloom_mask_);
        const uint32_t b2 = (uint32_t)((key >> bloom_shift_) & bloom_mask_);
        bloom_[b1 >> 6] |= (uint64_t)1 << (b1 & 63);
        bloom_[b2 >> 6] |= (uint64_t)1 << (b2 & 63);
    }

    bool BloomMay(uint64_t key) const {
        const uint32_t b1 = (uint32_t)(key & bloom_mask_);
        const uint32_t b2 = (uint32_t)((key >> bloom_shift_) & bloom_mask_);
        return ((bloom_[b1 >> 6] >> (b1 & 63)) & 1u) &&
               ((bloom_[b2 >> 6] >> (b2 & 63)) & 1u);
    }

    /* 二分查找 hash 对应的 score（记录按 hash 升序） */
    bool find(uint64_t h, float* out) const {
        if (version_ == kWordBiVersion) {
            const uint64_t key = h & kWordBiHashMask;
            if (!bloom_.empty() && !BloomMay(key)) return false;
            const char* base = (const char*)base_ + 12;
            uint32_t lo = 0, hi = count_;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2;
                /* 8 字节整读再掩掉高 16 位的分数：一次对齐加载 + and，
                   比 memcpy 6 字节的两段加载快 ~15ns/次，热路径几万次调用省上百 µs */
                uint64_t w = 0;
                std::memcpy(&w, base + (size_t)mid * kWordBiEntrySizeV2, 8);
                if ((w & kWordBiHashMask) < key) lo = mid + 1;
                else hi = mid;
            }
            if (lo >= count_) return false;
            uint64_t w = 0;
            std::memcpy(&w, base + (size_t)lo * kWordBiEntrySizeV2, 8);
            if ((w & kWordBiHashMask) != key) return false;
            if (out) *out = (float)(w >> 48) / kWordBiScoreScale;
            return true;
        }
        uint32_t lo = 0, hi = count_;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            uint64_t eh = 0;
            std::memcpy(&eh, (const char*)base_ + 12 + (size_t)mid * kWordBiEntrySizeV1,
                        sizeof(eh));
            if (eh < h) lo = mid + 1; else hi = mid;
        }
        if (lo >= count_) return false;
        const char* rec = (const char*)base_ + 12 + (size_t)lo * kWordBiEntrySizeV1;
        uint64_t eh = 0;
        float es = 0.0f;
        std::memcpy(&eh, rec, sizeof(eh));
        std::memcpy(&es, rec + 8, sizeof(es));
        if (eh != h) return false;
        if (out) *out = es;
        return true;
    }

    const void* base_ = nullptr;
    size_t      size_ = 0;
    ime::MappedFile map_;   /* 只读映射，析构自动解除 */
    uint32_t    count_ = 0;
    uint32_t    version_ = 0;
    /* 可选 Bloom 位图：只给 word_bin 这种 DP 热路径开，其它实例为空。 */
    std::vector<uint64_t> bloom_;
    uint32_t    bloom_mask_ = 0;
    uint32_t    bloom_shift_ = 0;
};

/* ------------------------------------------------------------------ */
/* 首字母单字表：initial.bin（26 个首字母 → 高频单字，声母整句用）        */
/*                                                                     */
/* 布局：[u32 magic 'INIT']                                             */
/*       26 个块（a..z）: [u16 n][n x {u16 wlen, word, f32 weight}]      */
/* 块内按权重降序；缺失时声母整句自动跳过单字边。                        */
/* ------------------------------------------------------------------ */

static const uint32_t kInitialMagic = 0x544E4949u;  // 'INIT'

class InitialTable {
public:
    bool open(const char* path);
    bool valid() const { return base_ != nullptr && blocked_ == 26; }
    /* 遍历某个首字母下的单字（已按权重降序） */
    template <class F>
    void for_each(char letter, F fn) const {
        if (!valid() || letter < 'a' || letter > 'z') return;
        const char* p = blocks_[letter - 'a'];
        if (!p) return;
        const char* end = (const char*)base_ + size_;
        if (p + 2 > end) return;
        uint16_t n = 0;
        std::memcpy(&n, p, 2);
        const char* q = p + 2;
        for (uint16_t i = 0; i < n; ++i) {
            if (q + 2 > end) return;
            uint16_t len = 0;
            std::memcpy(&len, q, 2);
            q += 2;
            if (q + len + 4 > end) return;
            float w = 0.0f;
            std::memcpy(&w, q + len, 4);
            fn(q, len, w);
            q += len + 4;
        }
    }

    ~InitialTable() = default;

private:
    const void* base_ = nullptr;
    size_t      size_ = 0;
    ime::MappedFile map_;   /* 只读映射，析构自动解除 */
    int         blocked_ = 0;
    const char* blocks_[26] = {nullptr};
};

struct ImeEngine {
    ime::FstReader fst;
    CandTable cand;
    AbbrevTable abbrev;      /* 简拼索引，缺文件时 valid()=false，功能自动关闭 */
    InitialTable initial;    /* 首字母单字表，声母整句的单字边，缺失时自动跳过 */
    ime::EmojiIndex emoji;   /* 表情索引，缺 emoji.bin 时 query 恒返回 0 */
    ime::EngIndex english;   /* 英文词库，缺 eng.bin 时英文候选自动关闭；
                                ensure_fresh 每次查询核对文件，下载后即时生效 */
    ime::ProDicts pro;       /* 专业领域词库（按需下载，pro/pro_*.txt），
                                一个都没有时 ready()=false 自动跳过；
                                ensure_fresh 每次查询核对，下载后即时生效 */
    ime::UserTrie user;
    std::string user_path;
    std::string user_dat;
    bool has_user_path = false;

    /* 用户 bigram：key = "前词\x01后词"，值是共现次数。
       组句靠它消除同音歧义（"在/再"、"是/事/时"），冷启动为空，
       用一段时间后贴合个人表达。只存本机，不上传。 */
    std::unordered_map<std::string, float> bigram;
    /* 字级搭配种子（与词典同目录的 bigram_seed.txt），从词库内部相邻字统计，
       给整句组句做冷启动：句首的"这是/这时"没有左上下文，只能靠字对。 */
    std::unordered_map<std::string, float> seed_bi;
    SeedBigram seed_bin;     /* 预编译种子（优先），缺失时退回文本 seed_bi */
    WordBigram word_bin;     /* 语料统计的词级搭配，缺失时只靠用户/字级 */
    WordBigram word_tri;     /* 语料统计的三元搭配，只用于 n-best 重排 */
    WordBigram word_uni;     /* 语料统计的词频 unigram，整句解码优先取它 */
    std::string bigram_path;
    bool has_bigram_path = false;

    /* 端侧神经重排器（ONNX）句柄，不透明指针，由 ime_open 加载（全平台编入）。
       模型文件缺失/加载失败时为 nullptr，整句重排自动跳过。类型是
       NeuralReranker*，但 core 不 include 它的定义，保持与 onnxruntime 解耦。 */
    void* reranker = nullptr;
    std::string last_word;   /* 上一个上屏的词，用来记 bigram */
    /* 最近上屏的 20 个词：同层候选里给刚用过的词一点加分 */
    std::deque<std::string> recent_words;
    /* 单字母预测的候选缓存：单个字母的前缀展开要遍历整棵 s 子树（~25ms），
       每个字母只算一次，之后只做上下文重排。 */
    std::unordered_map<std::string,
        std::vector<std::pair<std::string, float>>> letter_cache;

    /* 用户词的声母索引：键是「每音节首字母」（dongsitong → dst），值是词。
       用户词库小（几百到几千条），learn 后置为失效，下次简拼查询时整体重建。
       没有它，全拼学过的「董思佟」在打 dst 时永远不出现。 */
    std::unordered_map<std::string,
        std::vector<std::pair<std::string, float>>> user_initials;
    bool user_initials_valid = false;
    /* 缓存构建日（Unix 天数）。声母索引存的是"构建那一刻"的时间衰减值，
       而引擎是长活进程（IBus 守护 / Android 服务一跑数天）——跨天不重建，
       遗忘曲线就停在构建日，久不用的词不会淡出声母命中。
       UserInitials() 每次比对今天，跨天整体重建（学词失效仍走 valid=false）。 */
    uint16_t user_initials_day = 0;

    /* 引擎共享状态串行化锁：平台外壳可能把快照查询（ime_session_query_state）
       放后台线程、主线程同时做选词学习（ime_learn / 简拼索引失效重建），
       两者并发触碰 letter_cache / user_initials / user 词库 / bigram 等可变
       状态。所有这类访问（会话层 QueryCandidates 与 DoSelect 的学习调用）
       必须持有这把锁。注意：锁只保护引擎内容，不保护引擎对象生命周期——
       ime_close 前调用方仍须保证没有在途查询（Android 外壳 join 等待）。 */
    std::mutex api_mutex;
};

/* 模糊搜索的一条命中（已展开成候选词） */
struct FuzzyPick { std::string word; float weight; int dist; int key_cost; };

/* 音节表按长度降序排列，贪心最长匹配时优先尝试长音节 */
struct SyllableIndex {
    std::vector<std::string> by_len;  /* 所有音节，构建时按长度降序 */
    SyllableIndex() {
        by_len.assign(kImeSyllables, kImeSyllables + kImeSyllableCount);
        std::sort(by_len.begin(), by_len.end(),
                  [](const std::string& a, const std::string& b) {
                      if (a.size() != b.size()) return a.size() > b.size();
                      return a < b;
                  });
    }
    /* 判断 s[pos..pos+len) 是否为合法音节。
       原先逐条扫 401 个音节 + strlen，整句/声母解码里每个子串都要调
       很多次，累计占了大头；改成 string_view 哈希集合 O(1) 查表。 */
    static bool IsSyllable(const std::string& s, size_t pos, size_t len) {
        if (len == 0 || len > 6 || pos + len > s.size()) return false;
        static const std::unordered_set<std::string_view> kSet = [] {
            std::unordered_set<std::string_view> st;
            st.reserve((size_t)kImeSyllableCount * 2);
            for (int i = 0; i < kImeSyllableCount; ++i)
                st.emplace(kImeSyllables[i]);
            return st;
        }();
        return kSet.find(std::string_view(s.data() + pos, len)) != kSet.end();
    }
};

/* 一条解码结果：词序列 + 总分 + 词典词频合计（log10 尺度，未混入
   语料 unigram）。用于上层判断"两条句子的词频是否悬殊"——
   搭配紧密度只允许在词频接近的读法之间翻盘，频率悬殊时词典说了算。 */
struct DecodedSentence {
    std::vector<std::string> words;
    float score;
    float dict = 0.0f;
};

struct DecodedInitials {
    std::vector<std::string> words;
    float score;
};

extern "C" {

/* 用户词声母索引：pinyin → 每音节首字母串；实现放在 IsWholeSyllable 之后。
   声明与定义必须同处 extern "C" 之内（本文件内部辅助函数都在这个块里）。 */
const std::unordered_map<std::string,
    std::vector<std::pair<std::string, float>>>& UserInitials(ImeEngine* eng);

/* 用户词条目是否说得通（定义在 SyllableIndex 之后，这里先声明）。
   读/写两套：查询时严格（切不开就是废键），学词时放行——简拼(nh)、
   混拼(fenghl) 的键本来就不是完整拼音，那是刻意的缩写。 */
bool WordFitsPinyinQuery(const std::string& py, const std::string& word);
bool WordFitsPinyinLearn(const std::string& py, const std::string& word);

/* 上下文加分（用户 bigram + 字级种子），定义在整句模块里 */
float ContextBonus(ImeEngine* eng, const std::string& prev, const std::string& cur);

/* 把输入切成"音节单位"：能完整切分就用音节；否则前面尽量切出合法音节，
 * 剩余字母作为一个"半个音节"单位。例：went → wen|t，hello → he|llo。
 * 定义在后面与 SplitRec 一起实现，这里先声明给 ime_query_phrase 用。 */
bool SplitUnits(const std::string& pinyin, std::vector<std::string>& parts);


bool IsWholeSyllable(const std::string& u);

void ExpandPartialSyllable(const std::string& partial,
                                  std::vector<std::string>& out);

void FuzzyProgressive(ImeEngine* eng, const std::string& py, int max_edit,
                             std::vector<FuzzyPick>* out);

void NeighborSyllables(const std::string& s,
                              std::vector<std::pair<std::string, int>>& out);

int Utf8CharCount(const std::string& s);

float WordTightness(ImeEngine* eng, const std::string& word);

bool CanSplitAll(const std::string& s);

void EnumSplits(const std::string& s, size_t pos,
                       std::vector<std::string>& cur,
                       std::vector<std::vector<std::string>>* out, int cap);

bool WordFitsPinyinQuery(const std::string& py, const std::string& word);

bool WordFitsPinyinLearn(const std::string& py, const std::string& word);

bool DecodeSentence(ImeEngine* eng, const std::string& input, int max_paths,
                    std::vector<DecodedSentence>* out);

/* 辅助探针档（窄 beam）：句尾纠错、typo 纠错深搜等成批重复解码的兜底
   候选使用；主整句解码仍走 DecodeSentence 的 P4 放宽档。 */
bool DecodeSentenceProbe(ImeEngine* eng, const std::string& input, int max_paths,
                         std::vector<DecodedSentence>* out);

/* 句尾纠错探针：prefix 为固定前缀（前 S-1 个音节拼成的串），tails 为一组
   候选末音节；对每个 prefix+tails[i] 返回与 DecodeSentenceProbe(..., 1) 等价的
   top-1 整句（解码失败为空）。前缀 DP 只跑一次，各变体只补最后一步转移。 */
void DecodeSentenceTailVariants(ImeEngine* eng, const std::string& prefix,
                                const std::vector<std::string>& tails,
                                std::vector<std::vector<DecodedSentence>>* out);

bool DecodeInitials(ImeEngine* eng, const std::string& input, int max_paths,
                    std::vector<DecodedInitials>* out, bool whole_first = true);

int FormatSentenceCandidates(const std::vector<DecodedSentence>& cands,
                                    int letters, int max_results,
                                    ImeCandidate* out);

bool CandUtf8Valid(const char* s);

}  // extern "C"

#endif  // IME_INTERNAL_H

#include "ime_core.h"
#include "ime_emoji.h"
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

#ifdef _WIN32
#  include <windows.h>
#else
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace {

static std::string g_last_error;

void set_error(const char* msg) { g_last_error = msg ? msg : ""; }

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

    ~CandTable();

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
    bool owns_ = false;
    bool v3_ = false;
    uint32_t count_ = 0;
    uint32_t off_bytes_ = 4;
    const uint32_t* offsets_ = nullptr;
    const void* offsets3_ = nullptr;
};

bool CandTable::open(const char* path) {
#ifdef _WIN32
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        set_error("无法打开候选表文件");
        return false;
    }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(file, &sz) || sz.QuadPart == 0) {
        CloseHandle(file); set_error("候选表文件为空"); return false;
    }
    HANDLE map = CreateFileMappingA(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!map) { set_error("CreateFileMapping 失败"); return false; }
    void* base = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(map);
    if (!base) { set_error("MapViewOfFile 失败"); return false; }
    mapped_ = base; size_ = (size_t)sz.QuadPart; owns_ = true;
#else
    int fd = ::open(path, O_RDONLY);
    if (fd < 0) { set_error("无法打开候选表文件"); return false; }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        ::close(fd); set_error("候选表文件为空"); return false;
    }
    size_ = (size_t)st.st_size;
    void* base = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (base == MAP_FAILED) { set_error("mmap 失败"); return false; }
    mapped_ = base; owns_ = true;
#endif

    if (size_ < 8) { set_error("候选表文件太短"); return false; }
    const uint32_t* head = (const uint32_t*)mapped_;
    if (head[0] == kCandMagicV3) {
        /* v3：magic/count/off_bytes + 3 或 4 字节小端偏移数组 */
        if (size_ < 12) { set_error("候选表文件太短"); return false; }
        count_ = head[1];
        off_bytes_ = head[2];
        if (off_bytes_ != 3 && off_bytes_ != 4) {
            set_error("候选表偏移宽度非法");
            return false;
        }
        if (size_ < 12 + (size_t)count_ * off_bytes_) {
            set_error("候选表偏移数组越界");
            return false;
        }
        v3_ = true;
        offsets3_ = (const uint8_t*)mapped_ + 12;
        return true;
    }
    if (head[0] != kCandMagic) { set_error("候选表 magic 不匹配"); return false; }
    count_ = head[1];
    if (size_ < 8 + (size_t)count_ * 4) {
        set_error("候选表偏移数组越界"); return false;
    }
    offsets_ = head + 2;
    return true;
}

CandTable::~CandTable() {
    if (mapped_ && owns_) {
#ifdef _WIN32
        UnmapViewOfFile(mapped_);
#else
        munmap((void*)mapped_, size_);
#endif
    }
}

/* 用户权重：选过 2 次以上才给置顶大常数；只选过 1 次只当"一个中频词"。
 *
 * 原来 count=1 就给 100000，等于一次误选永久钉死：rmjfj 手滑选了
 * 「人们解放军」，之后任何路径都压不过它，还得手动清词库。第一次改成
 * 10200（相当于词频 200 的位置）——比生僻词高，被常见词压得过；
 * 同一条再选一次才升到置顶常数，与"确实常用"的语义对齐。 */
const float kUserOnceWeight = 10200.0f;

float user_boost(float count) {
    if (count >= 2.0f) return 100000.0f + std::log(1.0f + count);
    if (count >= 1.0f) return kUserOnceWeight + std::log(1.0f + count);
    /* 被"新选择"降级的旧默认：计数归零后仍留在词库（可改选回来），
       但排序掉到一次选择之下，避免旧词靠历史误选长期占位。 */
    return 5000.0f + std::log(1.0f + count);
}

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
    ~AbbrevTable();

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
    bool owns_ = false;
    bool has_py_ = false;    /* v2 起每个候选带拼音 */
    bool v3_ = false;
    uint32_t count_ = 0;
    uint32_t off_bytes_ = 4;
    const uint32_t* offsets_ = nullptr;
    const void* offsets3_ = nullptr;
    const ime::FstReader* fst_ = nullptr;
    const CandTable* cand_ = nullptr;
};

bool AbbrevTable::open(const char* path) {
#ifdef _WIN32
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 8) { CloseHandle(file); return false; }
    HANDLE map = CreateFileMappingA(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!map) return false;
    void* base = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(map);
    if (!base) return false;
    base_ = base; size_ = (size_t)sz.QuadPart; owns_ = true;
#else
    int fd = ::open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 8) { ::close(fd); return false; }
    size_ = (size_t)st.st_size;
    void* base = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (base == MAP_FAILED) return false;
    base_ = base; owns_ = true;
#endif
    const uint32_t* head = (const uint32_t*)base_;
    if (head[0] == kAbbrevMagicV3) {
        if (size_ < 12) return false;
        count_ = head[1];
        off_bytes_ = head[2];
        if (off_bytes_ != 3 && off_bytes_ != 4) return false;
        if (size_ < 12 + (size_t)count_ * off_bytes_) return false;
        v3_ = true;
        offsets3_ = (const uint8_t*)base_ + 12;
        return true;
    }
    if (head[0] == kAbbrevMagicV2) {
        has_py_ = true;
    } else if (head[0] != kAbbrevMagic) {
        return false;
    }
    /* v1 索引不含 py 字段，has_py_ 保持 false，for_each 会跳过那一跳 */
    count_ = head[1];
    if (size_ < 8 + (size_t)count_ * 4) return false;
    offsets_ = head + 2;
    return true;
}

AbbrevTable::~AbbrevTable() {
    if (base_ && owns_) {
#ifdef _WIN32
        UnmapViewOfFile(base_);
#else
        munmap((void*)base_, size_);
#endif
    }
}

const char* AbbrevTable::key_at(uint32_t i, uint16_t* len) const {
    const char* base = (const char*)base_;
    uint64_t off = offset_at(i);
    if (v3_) {
        if (off + 1 > size_) { *len = 0; return nullptr; }
        uint32_t n = (uint8_t)base[off];
        if (off + 1 + n > size_) { *len = 0; return nullptr; }
        *len = (uint16_t)n;
        return base + off + 1;
    }
    if (off + 2 > size_) { *len = 0; return nullptr; }
    uint16_t n = 0;
    std::memcpy(&n, base + off, 2);
    if (off + 2 + n > size_) { *len = 0; return nullptr; }
    *len = n;
    return base + off + 2;
}

bool AbbrevTable::find(const std::string& key, uint64_t* out_offset) const {
    if (!valid() || key.empty() || key.size() > 64) return false;
    uint32_t lo = 0, hi = count_;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint16_t len = 0;
        const char* k = key_at(mid, &len);
        if (!k) return false;
        int cmp = key.compare(0, std::string::npos, k, len);
        if (cmp == 0) {
            /* 指向候选条数 n */
            *out_offset = offset_at(mid) + (v3_ ? 1 : 2) + len;
            return true;
        }
        if (cmp < 0) hi = mid; else lo = mid + 1;
    }
    return false;
}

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
#ifdef _WIN32
        HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER sz;
        if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 12) {
            CloseHandle(file); return false;
        }
        HANDLE map = CreateFileMappingA(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        CloseHandle(file);
        if (!map) return false;
        void* base = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(map);
        if (!base) return false;
        base_ = base; size_ = (size_t)sz.QuadPart; owns_ = true;
#else
        int fd = ::open(path, O_RDONLY);
        if (fd < 0) return false;
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size < 12) { ::close(fd); return false; }
        size_ = (size_t)st.st_size;
        void* base = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (base == MAP_FAILED) return false;
        base_ = base; owns_ = true;
#endif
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

    ~SeedBigram() {
        if (base_ && owns_) {
#ifdef _WIN32
            UnmapViewOfFile(base_);
#else
            munmap((void*)base_, size_);
#endif
        }
    }

private:
    const void*          base_ = nullptr;
    size_t               size_ = 0;
    bool                 owns_ = false;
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

    static uint64_t hash_triple(const std::string& a, const std::string& b,
                                const std::string& c) {
        uint64_t h = hash_pair(a, b);
        h ^= 0x01u; h *= 1099511628211ull;
        for (unsigned char ch : c) { h ^= ch; h *= 1099511628211ull; }
        return h;
    }

    bool open(const char* path, uint32_t magic = kWordBiMagic) {
#ifdef _WIN32
        HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER sz;
        if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 12) {
            CloseHandle(file); return false;
        }
        HANDLE map = CreateFileMappingA(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        CloseHandle(file);
        if (!map) return false;
        void* base = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(map);
        if (!base) return false;
        base_ = base; size_ = (size_t)sz.QuadPart; owns_ = true;
#else
        int fd = ::open(path, O_RDONLY);
        if (fd < 0) return false;
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size < 12) { ::close(fd); return false; }
        size_ = (size_t)st.st_size;
        void* base = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (base == MAP_FAILED) return false;
        base_ = base; owns_ = true;
#endif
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
        return true;
    }

    bool valid() const { return base_ != nullptr && count_ > 0; }

    bool lookup(const std::string& a, const std::string& b, float* out) const {
        if (!valid() || a.empty() || b.empty()) return false;
        return find(hash_pair(a, b), out);
    }

    /* 三元组：只看前两个词 + 当前词，用于 n-best 重排（不进 DP） */
    bool lookup(const std::string& a, const std::string& b, const std::string& c,
                float* out) const {
        if (!valid() || a.empty() || b.empty() || c.empty()) return false;
        return find(hash_triple(a, b, c), out);
    }

    ~WordBigram() {
        if (base_ && owns_) {
#ifdef _WIN32
            UnmapViewOfFile(base_);
#else
            munmap((void*)base_, size_);
#endif
        }
    }

private:
    /* 二分查找 hash 对应的 score（记录按 hash 升序） */
    bool find(uint64_t h, float* out) const {
        if (version_ == kWordBiVersion) {
            const uint64_t key = h & kWordBiHashMask;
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
    bool        owns_ = false;
    uint32_t    count_ = 0;
    uint32_t    version_ = 0;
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

    ~InitialTable() {
        if (base_ && owns_) {
#ifdef _WIN32
            UnmapViewOfFile(base_);
#else
            munmap((void*)base_, size_);
#endif
        }
    }

private:
    const void* base_ = nullptr;
    size_t      size_ = 0;
    bool        owns_ = false;
    int         blocked_ = 0;
    const char* blocks_[26] = {nullptr};
};

bool InitialTable::open(const char* path) {
#ifdef _WIN32
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 4) { CloseHandle(file); return false; }
    HANDLE map = CreateFileMappingA(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!map) return false;
    void* base = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(map);
    if (!base) return false;
    base_ = base; size_ = (size_t)sz.QuadPart; owns_ = true;
#else
    int fd = ::open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 4) { ::close(fd); return false; }
    size_ = (size_t)st.st_size;
    void* base = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (base == MAP_FAILED) return false;
    base_ = base; owns_ = true;
#endif
    const uint32_t magic = *(const uint32_t*)base_;
    if (magic != kInitialMagic) return false;
    const char* p = (const char*)base_ + 4;
    const char* end = (const char*)base_ + size_;
    for (int i = 0; i < 26; ++i) {
        if (p + 2 > end) return false;
        blocks_[i] = p;
        uint16_t n = 0;
        std::memcpy(&n, p, 2);
        p += 2;
        for (uint16_t k = 0; k < n; ++k) {
            if (p + 2 > end) return false;
            uint16_t len = 0;
            std::memcpy(&len, p, 2);
            p += 2;
            if (p + len + 4 > end) return false;
            p += len + 4;
        }
    }
    blocked_ = 26;
    return true;
}

}  // namespace

struct ImeEngine {
    ime::FstReader fst;
    CandTable cand;
    AbbrevTable abbrev;      /* 简拼索引，缺文件时 valid()=false，功能自动关闭 */
    InitialTable initial;    /* 首字母单字表，声母整句的单字边，缺失时自动跳过 */
    ime::EmojiIndex emoji;   /* 表情索引，缺 emoji.bin 时 query 恒返回 0 */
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
    std::string bigram_path;
    bool has_bigram_path = false;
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
};

namespace {
/* user.txt → 同目录同名的 user.dat 快照，原 txt 直接当 WAL 用，零迁移 */
std::string DatPathOf(const std::string& user_path) {
    size_t dot = user_path.find_last_of('.');
    size_t sep = user_path.find_last_of("\\/");
    if (dot != std::string::npos && (sep == std::string::npos || dot > sep)) {
        return user_path.substr(0, dot) + ".dat";
    }
    return user_path + ".dat";
}

/* 简拼索引与候选表同目录，固定叫 abbrev.bin —— 不需要改打开参数 */
std::string AbbrevPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "abbrev.bin";
    return p.substr(0, sep + 1) + "abbrev.bin";
}

/* 首字母单字表与候选表同目录，固定叫 initial.bin —— 声母整句降级用 */
std::string InitialPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "initial.bin";
    return p.substr(0, sep + 1) + "initial.bin";
}

/* 表情索引与候选表同目录，缺文件时表情功能自动关闭 */
std::string EmojiPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "emoji.bin";
    return p.substr(0, sep + 1) + "emoji.bin";
}

/* 字级搭配种子与候选表同目录：优先 bigram_seed.bin，缺失时退回 .txt */
std::string SeedBigramBinPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "bigram_seed.bin";
    return p.substr(0, sep + 1) + "bigram_seed.bin";
}

std::string SeedBigramPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "bigram_seed.txt";
    return p.substr(0, sep + 1) + "bigram_seed.txt";
}

/* 词级搭配表与候选表同目录，固定叫 word_bigram.bin */
std::string WordBigramPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "word_bigram.bin";
    return p.substr(0, sep + 1) + "word_bigram.bin";
}

/* 三元搭配表同样同目录，固定叫 word_trigram.bin */
std::string WordTrigramPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "word_trigram.bin";
    return p.substr(0, sep + 1) + "word_trigram.bin";
}

/* 用户 bigram 与 user.txt 同目录，固定叫 bigram.txt */
std::string BigramPathOf(const std::string& user_path) {
    size_t sep = user_path.find_last_of("\\/");
    if (sep == std::string::npos) return "bigram.txt";
    return user_path.substr(0, sep + 1) + "bigram.txt";
}

/* 读 bigram.txt：每行 "前词\t后词\t次数"。坏行跳过，文件不存在当冷启动。 */
void LoadBigram(const std::string& path,
                std::unordered_map<std::string, float>& out) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return;
    std::string line;
    int guard = 0;
    while (std::getline(in, line) && ++guard < 2000000) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        std::string a = line.substr(0, t1);
        std::string b = line.substr(t1 + 1, t2 - t1 - 1);
        if (a.empty() || b.empty()) continue;
        float c = (float)std::atof(line.c_str() + t2 + 1);
        if (c <= 0.0f) continue;
        out[a + '\x01' + b] = c;
    }
}
}  // namespace

extern "C" {

/* 用户词声母索引：pinyin → 每音节首字母串；实现放在 IsWholeSyllable 之后。
   声明与定义必须同处 extern "C" 之内（本文件内部辅助函数都在这个块里）。 */
static std::string UserInitialsKey(const std::string& pinyin);
static const std::unordered_map<std::string,
    std::vector<std::pair<std::string, float>>>& UserInitials(ImeEngine* eng);

IME_API ImeEngine* ime_open(const char* fst_path, const char* keys_path,
                            const char* cand_path, const char* user_path) {
    g_last_error.clear();
    ImeEngine* eng = new (std::nothrow) ImeEngine();
    if (!eng) { set_error("内存不足"); return nullptr; }

    if (!eng->fst.open(fst_path, keys_path)) {
        set_error("无法打开 FST 或 key 索引");
        delete eng;
        return nullptr;
    }
    if (!eng->cand.open(cand_path)) {
        delete eng;
        return nullptr;
    }
    if (user_path) {
        eng->user_path = user_path;
        eng->has_user_path = true;
        eng->user_dat = DatPathOf(eng->user_path);
        eng->user.Open(eng->user_dat, eng->user_path);
        eng->bigram_path = BigramPathOf(eng->user_path);
        eng->has_bigram_path = true;
        LoadBigram(eng->bigram_path, eng->bigram);
    }
    /* 字级搭配种子：优先 mmap 预编译索引，缺失时退回文本解析。
       都没有就当没有，组句退化成纯 unigram */
    if (!eng->seed_bin.open(SeedBigramBinPathOf(cand_path).c_str())) {
        LoadBigram(SeedBigramPathOf(cand_path), eng->seed_bi);
    }
    /* 词级搭配表：构建期从开源语料统计，老安装包里没有就静默降级 */
    eng->word_bin.open(WordBigramPathOf(cand_path).c_str());
    /* 三元搭配表：只给整句 n-best 重排用，缺失时重排退化成只用 bigram */
    eng->word_tri.open(WordTrigramPathOf(cand_path).c_str(), kWordTriMagic);
    /* 简拼索引是可选的：老安装包里没有 abbrev.bin 就静默降级 */
    eng->abbrev.open(AbbrevPathOf(cand_path).c_str());
    eng->abbrev.attach(&eng->fst, &eng->cand);
    /* 首字母单字表同样可选：没有 initial.bin 时声母整句只走多字词 */
    eng->initial.open(InitialPathOf(cand_path).c_str());
    /* 表情索引同样可选，缺失不影响文字输入 */
    eng->emoji.load(EmojiPathOf(cand_path));
    return eng;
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
            float w = user_boost(h.count);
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

/* 用户词条目是否说得通（定义在 SyllableIndex 之后，这里先声明）。
   读/写两套：查询时严格（切不开就是废键），学词时放行——简拼(nh)、
   混拼(fenghl) 的键本来就不是完整拼音，那是刻意的缩写。 */
static bool WordFitsPinyinQuery(const std::string& py, const std::string& word);
static bool WordFitsPinyinLearn(const std::string& py, const std::string& word);

/* 上下文加分（用户 bigram + 字级种子），定义在整句模块里 */
float ContextBonus(ImeEngine* eng, const std::string& prev, const std::string& cur);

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
       UserHit 里的词是临时 std::string，先搬进 pool 保活，view 才不会悬空。 */
    {
        std::vector<ime::UserHit> uh;
        eng->user.Exact(py, uh);
        if (mode != IME_QUERY_EXACT) {
            eng->user.Prefix(py, uh);
        }
        std::vector<std::string> pool;
        pool.reserve(uh.size());
        for (const auto& h : uh) pool.push_back(h.word);
        for (size_t i = 0; i < uh.size(); ++i) {
            /* 说得通的才要：老版本学进去的垃圾词（键 1 个音节、词 3 个字）
               在这里被挡掉，不用等着清词库也就不再显示 */
            if (!WordFitsPinyinQuery(uh[i].pinyin, uh[i].word)) continue;
            float w = user_boost(uh[i].count);
            std::string_view key(pool[i]);
            auto it = merged.find(key);
            if (it == merged.end() || w > it->second.weight) {
                merged[key] = Merged{ w, 1 };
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

namespace {
/* 把输入切成"音节单位"：能完整切分就用音节；否则前面尽量切出合法音节，
 * 剩余字母作为一个"半个音节"单位。例：went → wen|t，hello → he|llo。
 * 定义在后面与 SplitRec 一起实现，这里先声明给 ime_query_phrase 用。 */
static bool SplitUnits(const std::string& pinyin, std::vector<std::string>& parts);
}

/* 分阶段候选的规模上限。拼音最长 32 字符，单位数不会超过它；
   单段最多长到 6 个字（成语 4 字，够覆盖绝大多数常用词）。 */
static const int kNunitMax = 32;
static const int kMaxSegChars = 20;   /* 单个词最多 20 字（长专名要能整词命中） */

/* 单位是否是完整音节。SplitUnits 会把未打完的尾巴留成半音节
   （went → wen|t，hello → he|llo），这类单位不能直接当拼音键查。 */
static bool IsWholeSyllable(const std::string& u) {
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

static const std::unordered_map<std::string,
    std::vector<std::pair<std::string, float>>>& UserInitials(ImeEngine* eng) {
    if (!eng->user_initials_valid) {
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
            eng->user_initials[key].emplace_back(h.word, h.count);
        }
        eng->user_initials_valid = true;
    }
    return eng->user_initials;
}

/* 把所有以 partial 开头的完整音节列出来：t → ta/tai/tan/tang/tao/te/ti/... */
static void ExpandPartialSyllable(const std::string& partial,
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

/* 模糊搜索的一条命中（已展开成候选词） */
struct FuzzyPick { std::string word; float weight; int dist; int key_cost; };

/* 模糊搜索：按编辑距离 1→2→3 递进。每加深一档，先数"展开后有多少个不同的
   候选词"，超过 64 条立即停止加深；最终仍统一展开，按 距离→键盘远近→词频
   排序，再截前 64 条。 */
static void FuzzyProgressive(ImeEngine* eng, const std::string& py, int max_edit,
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
static void NeighborSyllables(const std::string& s,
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

static int Utf8CharCount(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;   /* 只数 UTF-8 首字节 */
    }
    return n;
}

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

namespace {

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
const int   kSentTopW     = 24;      /* 每个区间最多取几条词 */
const int   kSentSpanMax  = 24;      /* 一条边最多覆盖 24 个字母（4 音节） */
const int   kSentStates   = 20;      /* 每个位置最多保留几个状态 */
const int   kSentPerWord  = 3;       /* 同一个词在同一位置最多留几条前驱（K-best 要能分叉） */
const int   kSentMaxChars = 20;      /* 单个词最多 20 字（与短语 DP 一致） */
/* 备选断句的分数门槛：比最优差超过这个分数就不给。
   差 2 分以上基本是"硬凑出来的另一种切法"——jintianbangnizuodianshenme
   的最优是「今天帮你做点什么」，第二名「今天帮你做的按什么」差 2.04，
   属于靠 的/按 拼出来的病句。真歧义（这是/这时、吃饭吧/吃饭把）差值
   都在 0.1~0.8，不会被这条挡掉。 */
const float kSentAltMargin = 1.80f;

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
    auto it = eng->bigram.find(prev + '\x01' + cur);
    if (it != eng->bigram.end()) {
        pc.score = kSentBiScale * std::log10(1.0f + it->second);
        pc.cap = pc.score;              /* 用户 bigram 不封顶 */
        return pc;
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

static bool CanSplitAll(const std::string& s) {
    std::vector<signed char> memo(s.size() + 1, -1);
    return CanSplitAllRec(s, 0, memo);
}

/* 枚举 s 的全部音节切分（xian → [xian] 与 [xi][an]）。
   混拼要试每种切分，因为它们折出的简拼键各不相同。 */
static void EnumSplits(const std::string& s, size_t pos,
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
static bool SplitUnits(const std::string& pinyin, std::vector<std::string>& parts) {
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

}  // namespace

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
static bool WordFitsPinyinQuery(const std::string& py, const std::string& word) {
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
static bool WordFitsPinyinLearn(const std::string& py, const std::string& word) {
    int chars = 0;
    if (!CjkCharCount(word, &chars)) return true;
    /* 单字只能按自己的完整拼音学（bing → 兵）；bj 这类缩写键不是兵的拼音，
       学进去只会变成整词置顶的垃圾条目。多字词的缩写键不受这条限制。 */
    if (chars <= 1) return IsWholeSyllable(py);
    const int syl = MaxSyllableCount(py);
    if (syl < 0) return py.size() >= (size_t)chars;   /* 缩写键至少要有这么多字母 */
    return chars <= syl;
}

namespace {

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

/* 一条解码结果：词序列 + 总分 */
struct DecodedSentence {
    std::vector<std::string> words;
    float score;
};

/* 组句核心：纯小写拼音串 → 最多 max_paths 条候选句（按分数降序、已去重）。
   整串必须能被完整解码；解不全（还在打字/打错）返回 false，交给 phrase。
   抽成独立函数是为了让 ime_learn 在整句上屏时能按同一套切分逐词记 bigram，
   否则学到的只有"整句"这一个单位，上下文永远学不出来。 */
bool DecodeSentence(ImeEngine* eng, const std::string& input, int max_paths,
                    std::vector<DecodedSentence>* out) {
    /* 先切音节网格：' 是用户写的硬边界，其余按最长匹配。
       网格定死之后，一条边覆盖几个音节就是几个字——「xian」只能是「先」，
       要「西安」得打「xi'an」。 */
    std::string s;
    std::vector<int> grid;
    if (!BuildSyllableGrid(input, &s, &grid)) return false;

    const int L = (int)s.size();
    if (L < 4 || L > 32) return false;   /* 太短不必组句，太长错一字母整句就崩 */
    const int S = (int)grid.size() - 1;  /* 音节数 */
    if (S <= 0) return false;

    std::vector<std::string> pool_word;
    std::vector<std::vector<SentState>> dp(S + 1);
    dp[0].push_back(SentState{0.0f, -1, -1, -1});

    for (int g = 0; g < S; ++g) {
        if (dp[g].empty()) continue;
        const int i = grid[g];
        /* 从第 g 个音节往后取 k 个音节做一条边，词的字数必须等于 k */
        for (int k = 1; g + k <= S && k <= kSentMaxChars; ++k) {
            const int j = grid[g + k];
            if (j - i > kSentSpanMax) break;
            const int chars = k;
            const std::string key = s.substr((size_t)i, (size_t)(j - i));
            ImeCandidate buf[64];
            const int n = ime_query(eng, key.c_str(), IME_QUERY_EXACT, 0, 64, buf);
            if (n <= 0) continue;

            int added = 0;
            for (int t = 0; t < n && added < kSentTopW; ++t) {
                if (Utf8CharCount(buf[t].word) != chars) continue;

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
                    if (dw < 0) dw = (chars >= 2) ? 4.30f : 4.00f;
                    else dw += 0.20f;      /* 学过 = 用户常用，给一点点加成 */
                    wl = dw;
                } else {
                    if (w > 10000.0f) w -= 10000.0f;   /* 去掉精确命中的置顶常数 */
                    wl = w / 100.0f;                   /* log10(freq) */
                }
                if (wl > 6.00f) wl = 6.00f;           /* 字典最高频词约 5.5，再高是异常值 */
                float uni = wl - kSentSegCost + kSentLenBonus * (chars - 1);
                if (chars == 1) {
                    uni -= kSentSinglePen;
                    if (IsCliticChar(buf[t].word)) uni -= kSentCliticPen;
                } else {
                    /* 可信词频门槛按字数分档：词越长，词频天然越低，
                       用同一个门槛会把"这件事/岂有此理"这类正常长词全毙掉。
                       低于门槛的按差距线性降权——"吉安"(3.5) 这类地名、
                       "青帮"这类低频词段成本占的便宜就被收回来了。 */
                    float gate = chars == 2 ? kSentLowFreq
                               : (chars == 3 ? kSentLowFreq - 0.5f
                                             : kSentLowFreq - 0.9f);
                    if (wl < gate) uni -= (gate - wl) * kSentLowPen;
                }

                pool_word.push_back(buf[t].word);
                const int wid = (int)pool_word.size() - 1;
                if (g_sent_debug) {
                    std::fprintf(stderr, "  edge [%d,%d) %-10s w=%.2f chars=%d uni=%.2f\n",
                                 i, j, buf[t].word, (double)w, chars, (double)uni);
                }

                /* 前驱取前 kSentPerWord 条，而不是只取最优的那一条。
                   只留最优前驱，K-best 就只能"换最后一个词"：zheshiwodezeren
                   的「这是我的责任」和「这时我的责任」结尾都是「责任」，
                   选最优前驱后只留下「这时」，另一条被无声删掉。 */
                std::vector<std::pair<float, int>> tops;
                tops.reserve(dp[g].size());
                for (int ps = 0; ps < (int)dp[g].size(); ++ps) {
                    float sc = dp[g][ps].score + uni;
                    if (dp[g][ps].word_id >= 0) {
                        sc += ContextBonus(eng, pool_word[dp[g][ps].word_id],
                                           buf[t].word);
                    }
                    tops.push_back(std::make_pair(sc, ps));
                }
                const size_t take = std::min(tops.size(), (size_t)kSentPerWord);
                std::partial_sort(tops.begin(), tops.begin() + take, tops.end(),
                                  [](const std::pair<float, int>& a,
                                     const std::pair<float, int>& b) {
                                      return a.first > b.first;
                                  });

                std::vector<SentState>& vec = dp[g + k];
                for (size_t u = 0; u < take; ++u) {
                    const float sc = tops[u].first;
                    const int ps = tops[u].second;
                    /* 每个词最多留 kSentPerWord 条（同词不同前驱），超了替换最差的 */
                    int same = 0, worst = -1;
                    for (int s = 0; s < (int)vec.size(); ++s) {
                        if (vec[s].word_id != wid) continue;
                        ++same;
                        if (worst < 0 || vec[s].score < vec[worst].score) worst = s;
                    }
                    if (same < kSentPerWord) {
                        vec.push_back(SentState{sc, wid, g, ps});
                    } else if (worst >= 0 && sc > vec[worst].score) {
                        vec[worst] = SentState{sc, wid, g, ps};
                    }
                }
                if ((int)vec.size() > kSentStates) {
                    std::partial_sort(vec.begin(), vec.begin() + kSentStates, vec.end(),
                                      [](const SentState& a, const SentState& b) {
                                          return a.score > b.score;
                                      });
                    vec.resize(kSentStates);
                }
                ++added;
            }
        }
    }

    if (dp[S].empty()) return false;

    /* 同一个句子可能有多种切分（做点什么 = 整词，也可以 做|点|什么），
       文本相同就该只留一条，而且要留**分数最高**的那条。
       原来按"先到先留"去重，先遍历到的往往是分数更低的那一种，
       于是「今天帮你坐垫什么」赢了「今天帮你做点什么」。 */
    std::unordered_map<std::string, size_t> seen;
    std::vector<DecodedSentence> cands;
    for (int e = 0; e < (int)dp[S].size(); ++e) {
        std::vector<int> path;
        int pos = S, idx = e;
        while (pos > 0 && idx >= 0) {
            const SentState& st = dp[pos][idx];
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
        d.score = dp[S][e].score;
        /* 句末语气词加分：只影响最终排序，不参与 Viterbi，
           否则会把前面所有路径的分数基准都带偏 */
        if (!path.empty()) {
            const std::string& last = pool_word[path.back()];
            if (Utf8CharCount(last) == 1 && IsTailParticle(last)) {
                d.score += kSentTailBonus;
            }
        }
        std::string joined;
        for (int wid : path) {
            d.words.push_back(pool_word[wid]);
            joined += pool_word[wid];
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
       几条完整句子再复核一遍（未封顶搭配 + 三元搭配）。DP 的裁剪不变，
       所以不存在"重排把好路径选丢了"的问题——只是换最终名次。 */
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
               cands[0].score - cands[keep].score <= kSentAltMargin) {
            ++keep;
        }
        cands.resize(keep);
    }
    if (max_paths > 0 && (int)cands.size() > max_paths) cands.resize(max_paths);
    out->swap(cands);
    return true;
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

struct DecodedInitials {
    std::vector<std::string> words;
    float score;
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
        ImeCandidate buf[16];
        const int n =
            ime_query_abbrev(eng, in.substr(pos, span).c_str(), 16, buf);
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
    const size_t keep = std::min(vec.size(), (size_t)kInitTopWords);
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
                    std::vector<DecodedInitials>* out, bool whole_first = true) {
    const int n = (int)input.size();
    if (n < 2 || n > 24) return false;
    for (char c : input) {
        if (c < 'a' || c > 'z') return false;
    }

    /* 边只跟 (起点, 跨度) 有关，先算好，DP 时直接复用 */
    std::vector<std::vector<std::vector<InitEdge>>> edges((size_t)n);
    for (int i = 0; i < n; ++i) {
        const int max_span = std::min(kInitMaxSpan, n - i);
        edges[i].resize((size_t)max_span + 1);
        for (int span = 1; span <= max_span; ++span) {
            CollectInitEdges(eng, input, i, span, &edges[i][span]);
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
            if ((int)next.size() > kInitBeam) {
                std::partial_sort(next.begin(), next.begin() + kInitBeam,
                                  next.end(),
                                  [](const InitState& a, const InitState& b) {
                                      return a.score > b.score;
                                  });
                next.resize(kInitBeam);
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
    if (ends.size() > 64) ends.resize(64);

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
           (keep < 2 || cands[0].score - cands[keep].score <= kSentAltMargin)) {
        ++keep;
    }
    cands.resize(keep);
    if (max_paths > 0 && (int)cands.size() > max_paths) cands.resize(max_paths);
    out->swap(cands);
    return true;
}

}  // namespace

/* 把解码结果格式化成候选。整句至少 3 个字才算句子：wukai 会被解成
   「舞慨」这种两个字的东西，它一插到候选最前就把词组路径辛苦排好的
   「五开」挤到后面去了。两个字以内的输入，词组候选本来就够用。 */
static int FormatSentenceCandidates(const std::vector<DecodedSentence>& cands,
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

IME_API int ime_query_sentence(ImeEngine* eng, const char* pinyin,
                               int max_results, ImeCandidate* out) {
    if (!eng || !pinyin || !out || max_results <= 0) return 0;
    /* 原样传给 DecodeSentence：' 是音节分隔符，必须保留；
       只把非小写字母的字符剔掉（大写由调用方先转小写） */
    std::string raw;
    int letters = 0;
    for (const char* p = pinyin; *p; ++p) {
        if (*p >= 'a' && *p <= 'z') { raw.push_back(*p); ++letters; }
        else if (*p == '\'') raw.push_back(*p);
    }

    std::vector<DecodedSentence> cands;
    /* 多要几条：下面会过滤掉 3 字以下的短句，不预留余地会把好候选顶掉 */
    if (!DecodeSentence(eng, raw, max_results + 4, &cands)) return 0;
    return FormatSentenceCandidates(cands, letters, max_results, out);
}

IME_API int ime_query_abbrev_sentence(ImeEngine* eng, const char* initials,
                                      int max_results, ImeCandidate* out) {
    if (!eng || !initials || !out || max_results <= 0) return 0;
    const std::string key(initials);
    /* 整串本身就是合法拼音（dao / nihao）时，说明用户在打全拼：
       交给全拼路径，不能拆成 da|o 冒出"蛋糕偶"这类声母整句候选。
       混拼（ime_query_mix）也有同一条守卫。 */
    if (CanSplitAll(key)) return 0;
    std::vector<DecodedInitials> cands;
    if (!DecodeInitials(eng, key, max_results, &cands)) return 0;

    /* 首词相同、分数相差不大的多词候选，按尾词的词内搭配紧密度打破平手。
       mihss 的 模糊搜索 / 模糊损失 都来自 mi≈mo + ss，单看词频 损失 更高，
       但 搜索 本身是更紧的词，用户打的正是 模糊搜索。只重排近分同首词的
       一组，明显更优的候选不受影响。 */
    const float kTieMargin = 0.6f;
    for (size_t i = 0; i + 1 < cands.size();) {
        size_t j = i + 1;
        while (j < cands.size() &&
               cands[j].words.size() >= 2 &&
               cands[j].words.front() == cands[i].words.front() &&
               cands[i].score - cands[j].score <= kTieMargin) {
            ++j;
        }
        if (j - i > 1 && cands[i].words.size() >= 2) {
            std::stable_sort(cands.begin() + i, cands.begin() + j,
                [eng](const DecodedInitials& a, const DecodedInitials& b) {
                    return WordTightness(eng, a.words.back()) >
                           WordTightness(eng, b.words.back());
                });
        }
        i = j;
    }

    int n = 0;
    for (const auto& c : cands) {
        std::string joined;
        for (const auto& w : c.words) joined += w;
        if (joined.size() >= sizeof(out[0].word)) continue;
        std::strncpy(out[n].word, joined.c_str(), sizeof(out[n].word) - 1);
        out[n].word[sizeof(out[n].word) - 1] = '\0';
        out[n].weight = c.score;
        out[n].is_user = 0;
        out[n].pinyin_len = (int)key.size();   /* 选中即吃掉整串 */
        if (++n >= max_results) break;
    }
    return n;
}

/* 列出一段字母串所有"缩写形态"：每个音节要么保留全拼、要么只留声母。
   dabaosc → dbsc（da|bao|s|c）。学词时用它把同一个词也挂到缩写键上：
   用户用全拼/混打选过一次「打包上传」，下次打 dbsc 就能直接出。 */
static void EnumerateAbbrevKeys(const std::string& s, size_t pos,
                                std::string* key,
                                std::unordered_set<std::string>* out,
                                int* budget) {
    if (*budget <= 0) return;
    if (pos == s.size()) {
        if (key->size() >= 2 && out->insert(*key).second) --*budget;
        return;
    }
    const char c = s[pos];
    const bool init = std::strchr("bpmfdtnlgkhjqxrzcsyw", c) != nullptr;
    /* 双字母声母 zh/ch/sh 也要能整体当一个键位 */
    bool two = false;
    if (pos + 1 < s.size()) {
        const char c1 = s[pos + 1];
        two = (c == 'z' && c1 == 'h') || (c == 'c' && c1 == 'h') ||
              (c == 's' && c1 == 'h');
    }
    if (two) {
        key->push_back(c);
        EnumerateAbbrevKeys(s, pos + 2, key, out, budget);
        key->pop_back();
    }
    if (init) {
        key->push_back(c);
        EnumerateAbbrevKeys(s, pos + 1, key, out, budget);
        key->pop_back();
    }
    for (int len = 2; len <= 6 && pos + (size_t)len <= s.size(); ++len) {
        if (!SyllableIndex::IsSyllable(s, (int)pos, len)) continue;
        key->push_back(c);
        EnumerateAbbrevKeys(s, pos + (size_t)len, key, out, budget);
        key->pop_back();
    }
}

IME_API void ime_learn_abbrev_sentence(ImeEngine* eng, const char* initials,
                                       const char* sentence, float delta) {
    if (!eng || !initials || !sentence || delta <= 0) return;
    const std::string key(initials);
    const std::string target(sentence);
    if (target.empty()) return;
    eng->user_initials_valid = false;   /* 用户词变了，声母索引下次重建 */

    std::vector<DecodedInitials> cands;
    /* 学词时要拿到"按词拆开"的路径来记 bigram，所以关闭整词置顶 */
    if (DecodeInitials(eng, key, 8, &cands, false)) {
        for (const auto& c : cands) {
            std::string joined;
            for (const auto& w : c.words) joined += w;
            if (joined != target) continue;

            /* 字和词分开处理：
               词组：只记一条"规范声母串"（每音节一个字母，长度=字数），
                     查询时任何组合都会折回这条键，不用把各种形态都存下来。
               单字：没有「缩写」可言（一个音节就是它自己），只在用户敲了
                     完整拼音（key 长度 >= 2）时记一条，1 字母键不进词库，
                     免得被当成词组简拼（li → 里 污染 lixg 的老坑）。 */
            const int chars = Utf8CharCount(target);
            if (chars >= 2 && chars <= 12) {
                /* 完整全拼（nihao 能整段切成音节）时，词频要同时落到全拼键下。
                   否则这里只记声母键 nh，下次打全拼 nihao 走全拼查询，
                   查不到用户词，用户词频对全拼输入就整个失效了——表现就是
                   「全拼选过的词下次还要重新选」。 */
                if (CanSplitAll(key) && WordFitsPinyinLearn(key, target)) {
                    eng->user.Add(key, target, delta);
                    std::vector<ime::UserHit> fsib;
                    eng->user.Exact(key, fsib);
                    for (const auto& h : fsib) {
                        if (h.word != target && h.count > 0.0f) {
                            eng->user.Add(key, h.word, -h.count);
                        }
                    }
                }
                std::string learn_key = key;
                if (key.size() > (size_t)chars) {
                    std::unordered_set<std::string> alt;
                    int budget = 32;
                    std::string buf;
                    EnumerateAbbrevKeys(key, 0, &buf, &alt, &budget);
                    for (const auto& k2 : alt) {
                        if ((int)k2.size() == chars) {
                            learn_key = k2;
                            break;
                        }
                    }
                }
                if (WordFitsPinyinLearn(learn_key, target)) {
                    eng->user.Add(learn_key, target, delta);
                    /* 同一个键下用户这次明确选了别的词：把旧的默认词计数清零
                       （保留可改选回来，但排序掉到"一次选择"之下）。否则旧词
                       靠历史空格上屏/误选被钉在最高档，新选的词永远排不上来
                       —— dbsc 带病上场 vs 打包上传 就是这个问题。 */
                    std::vector<ime::UserHit> sib;
                    eng->user.Exact(learn_key, sib);
                    for (const auto& h : sib) {
                        if (h.word != target && h.count > 0.0f) {
                            eng->user.Add(learn_key, h.word, -h.count);
                        }
                    }
                }
            } else if (chars == 1 && key.size() >= 2 &&
                       WordFitsPinyinLearn(key, target)) {
                eng->user.Add(key, target, delta);
            }

            /* 最近用词：按顺序压栈，最后一个词留在队首（最新） */
            for (const auto& w : c.words) {
                eng->recent_words.push_front(w);
            }
            while (eng->recent_words.size() > 20) eng->recent_words.pop_back();

            /* 逐词记 bigram，与全拼整句上屏走同一套落盘逻辑 */
            std::FILE* fp = nullptr;
            if (eng->has_bigram_path) {
                for (const auto& cur : c.words) {
                    if (!eng->last_word.empty() && eng->last_word != cur &&
                        cur.size() < 32 && eng->last_word.size() < 32) {
                        const std::string bk = eng->last_word + '\x01' + cur;
                        float& cnt = eng->bigram[bk];
                        cnt += delta;
                        if (!fp) fp = std::fopen(eng->bigram_path.c_str(), "ab");
                        if (fp) {
                            std::fprintf(fp, "%s\t%s\t%.0f\n",
                                         eng->last_word.c_str(), cur.c_str(),
                                         (double)cnt);
                        }
                    }
                    eng->last_word = cur;
                }
            } else if (!c.words.empty()) {
                eng->last_word = c.words.back();
            }
            if (fp) std::fclose(fp);
            return;
        }
    }

    /* 解不出这条路径（候选被改过/输入已变）：退回普通学词 */
    ime_learn(eng, initials, sentence, delta);
}

IME_API int ime_split_syllables(const char* pinyin,
                                char out[][32], int max_syllables) {
    if (!pinyin || !out || max_syllables <= 0) return 0;
    /* SplitUnits 已经把 ' 当硬边界处理，这里只需要去掉非法字符的兜底 */
    std::vector<std::string> parts;
    if (!SplitUnits(std::string(pinyin), parts) || parts.empty()) return 0;

    int n = (int)parts.size();
    if (n > max_syllables) n = max_syllables;
    for (int i = 0; i < n; ++i) {
        std::strncpy(out[i], parts[i].c_str(), 31);
        out[i][31] = '\0';
    }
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
       所以除了原串，还要用折出的简拼键去查。 */
    {
        std::vector<std::string> ukeys;
        ukeys.push_back(in);
        for (const auto& cut : cuts) {
            std::string uk;
            uk.reserve(cut.size() + rest.size());
            for (const auto& s2 : cut) uk.push_back(s2[0]);
            uk += rest;
            ukeys.push_back(std::move(uk));
        }
        for (const auto& uk : ukeys) {
            std::vector<ime::UserHit> uh;
            eng->user.Exact(uk, uh);
            for (const auto& h : uh) {
                /* 学习端存的本来就是声母键（dbsc），用 Query 的完整拼音校验会误杀 */
                if (!WordFitsPinyinLearn(uk, h.word)) continue;
                float w = user_boost(h.count);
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
static bool CandUtf8Valid(const char* s) {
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
        merged.push_back(c);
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

    /* 整句只解一次：既用于输出，也用于判断上面那条"可不可信" */
    std::vector<DecodedSentence> sents;
    bool sent_credible = false;
    if (letters) {
        std::vector<DecodedSentence> paths;
        if (DecodeSentence(eng, in, max_results + 4, &paths)) {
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
                if ((int)sents.size() >= 4) break;
            }
        }
    }
    /* 分数咬得很紧的整句读法，按词内字级搭配紧密度打破平手：
       打模型/大模型 都是「X + 模型」，单字「打」(402.9) 只比「大」(402.4)
       高 0.5，但 大→模 有搭配证据、打→模 没有。只动近分的一小段，
       不改变明显更优的读法。 */
    if (sents.size() > 1) {
        const float tie = 0.05f;
        for (size_t i = 0; i + 1 < sents.size();) {
            size_t j = i + 1;
            while (j < sents.size() && sents[i].score - sents[j].score <= tie) {
                ++j;
            }
            if (j - i > 1) {
                std::stable_sort(sents.begin() + i, sents.begin() + j,
                    [eng](const DecodedSentence& a, const DecodedSentence& b) {
                        std::string wa, wb;
                        for (const auto& w : a.words) wa += w;
                        for (const auto& w : b.words) wb += w;
                        return WordTightness(eng, wa) > WordTightness(eng, wb);
                    });
            }
            i = j;
        }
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
           分数没更高却盖住了原输入整句。 */
        for (int i = 0; i < n; ++i) {
            if (sents.empty() || fx[i].weight > sents[0].score + 0.25f) {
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
       bigram）明显更高，就排到精确整句前面。不硬编码任何虚词，
       正误只由句子自身的上下文打分决定。 */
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
                    ImeCandidate c{};
                    std::strncpy(c.word, best_word.c_str(), sizeof(c.word) - 1);
                    c.word[sizeof(c.word) - 1] = '\0';
                    c.weight = best_score;
                    c.is_user = 0;
                    c.pinyin_len = in_letters;   /* 选中吃掉整串输入 */
                    push(c);
                }
            }
        }
    }
    /* 4) 整句组句 */
    {
        ImeCandidate sn[4];
        const int n = FormatSentenceCandidates(sents, in_letters, 4, sn);
        for (int i = 0; i < n; ++i) push(sn[i]);
    }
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

    /* 7) 候选仍不足 10 个、且整串不是词典里的键：用整串编辑距离 1→2→3 的
       模糊结果补齐（含单字），超过 64 个候选词就停止加深，排序后取前 64。
       替换/插入/删除都算距离 1：shsng、shng 都能找回 shang。
       整串本身就是词条（neng→能）时不掺模糊结果，避免"完美命中还乱补"。 */
    /* 整句已经可信（能切出多字词、读起来像正常句子）时，缺的候选由整句/
       词组/缩写去补，不再对整串跑编辑距离 1-3 的全库模糊——正常长句和
       打了一半的拼音就是因为这条 1→3 递进把单键耗时推到 15-40ms。
       只有"整句不可信"的畸形/打错串才补模糊，并且按长度限制最大距离：
       长串整串差 2-3 个字母的模糊命中价值很低，代价却随长度和距离暴涨。 */
    if (letters && (int)merged.size() < 10 && in.size() >= 4 && !sent_credible) {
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
                if ((int)merged.size() >= 10) break;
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

IME_API void ime_learn(ImeEngine* eng, const char* pinyin,
                       const char* word, float delta) {
    if (!eng || !pinyin || !word || delta <= 0) return;
    std::string py(pinyin), w(word);
    eng->user_initials_valid = false;   /* 用户词变了，声母索引下次重建 */

    /* 最近上屏：同层候选里给刚用过的词一点加分（最多记 20 个） */
    eng->recent_words.push_front(w);
    if (eng->recent_words.size() > 20) eng->recent_words.pop_back();

    /* ' 只是音节分隔符，不进用户词库的键（查询时会剥掉，存进去就永远查不到） */
    std::string py_key;
    py_key.reserve(py.size());
    for (char c : py) if (c != '\'') py_key.push_back(c);

    /* 整句上屏（>4 字）不塞进用户词库——那种条目下次多半用不上，只会
       把 user.txt 撑大；句子的价值在词与词的搭配上，走下面的 bigram。
       同时校验拼音键装得下这个词：自动成词在边界情况下会拼出
       "neng → 能能用" 这种对不上的条目，学进去就会排在「能」旁边。 */
    const int wc = Utf8CharCount(w);
    if (wc <= 4 && WordFitsPinyinLearn(py, w)) {
        eng->user.Add(py_key, w, delta);
        /* 多字词改选要能翻盘：同键旧词若被选过两次以上（100000+），
           新词只有一次（10200+），不降级就永远排在后面——用户反馈的
           dongsitong 先学「董思同」两次、再选「董思佟」一次就是这种情况。
           与 ime_learn_abbrev_sentence 的缩写键降级保持一致。
           单字不降级：同一个音本来就允许多个常用字各留各的次数。 */
        if (wc >= 2 && delta > 0.0f) {
            std::vector<ime::UserHit> sib;
            eng->user.Exact(py_key, sib);
            for (const auto& h : sib) {
                if (h.word != w && h.count > 0.0f) {
                    eng->user.Add(py_key, h.word, -h.count);
                }
            }
        }
    }

    /* 学 bigram：上一个上屏词 + 这个词。组句靠它消歧
       （"在/再"、"是/事/时"这类纯靠上下文才能定的同音词）。
       整句上屏时用组句的同一套切分拆成词序列，逐对记；
       否则学到的只有整句一个单位，上下文永远学不出来。 */
    std::vector<std::string> seq;
    if (Utf8CharCount(w) > 4) {
        std::string clean;
        for (char c : py) {
            if (c >= 'a' && c <= 'z') clean.push_back(c);
        }
        std::vector<DecodedSentence> cands;
        if (DecodeSentence(eng, clean, 1, &cands) && !cands.empty()) {
            std::string joined;
            for (const auto& x : cands[0].words) joined += x;
            if (joined == w) seq = cands[0].words;   /* 只认能对上原文的切分 */
        }
    }
    if (seq.empty()) seq.push_back(w);

    if (!eng->has_bigram_path) {
        eng->last_word = seq.back();
        return;
    }
    std::FILE* fp = nullptr;
    for (const auto& cur : seq) {
        if (!eng->last_word.empty() && eng->last_word != cur &&
            cur.size() < 32 && eng->last_word.size() < 32) {
            const std::string key = eng->last_word + '\x01' + cur;
            float& c = eng->bigram[key];
            c += delta;
            if (!fp) fp = std::fopen(eng->bigram_path.c_str(), "ab");
            if (fp) {
                std::fprintf(fp, "%s\t%s\t%.0f\n", eng->last_word.c_str(),
                             cur.c_str(), (double)c);
            }
        }
        eng->last_word = cur;
    }
    if (fp) std::fclose(fp);   /* 立即落盘：输入法进程随时可能被结束 */
}

IME_API int ime_query_emoji(ImeEngine* eng, const char* query,
                            int max_results, ImeCandidate* out) {
    if (!eng || !query || !*query || max_results <= 0 || !out) return 0;
    return eng->emoji.query(query, max_results, out);
}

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
       syl=0：用户学过就是最强的证据，不吃单字罚。 */
    {
        std::vector<ime::UserHit> uh;
        eng->user.Exact(digits, uh);
        for (const ime::UserHit& h : uh) {
            if (h.word.empty() || !CandUtf8Valid(h.word.c_str())) continue;
            const float w = 8.0f + std::log10(1.0f + h.count);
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

IME_API void ime_break_context(ImeEngine* eng) {
    if (!eng) return;
    eng->last_word.clear();
}

IME_API const char* ime_last_error(void) {
    return g_last_error.c_str();
}

IME_API void ime_close(ImeEngine* eng) {
    delete eng;
}

}  // extern "C"

#include "ime_core.h"
#include "ime_fst.h"
#include "ime_syllables.h"
#include "ime_user_trie.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
/* 文件布局：                                                           */
/*   [uint32 magic = 'C','A','N','D']                                   */
/*   [uint32 count]                                                     */
/*   [uint32 offsets[count]]   每项=该拼音候选块在文件内的字节偏移        */
/*   ... 候选块 ...                                                      */
/*                                                                     */
/* 候选块：                                                              */
/*   [uint32 n]                                                         */
/*   n x { [uint16 len][bytes UTF-8][float weight] }                    */
/* ------------------------------------------------------------------ */

static const uint32_t kCandMagic = 0x444E4143u;  // 'CAND'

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
        uint32_t n = 0;
        std::memcpy(&n, base + offset, 4);
        if (n > 10000) return;
        const char* q = base + offset + 4;
        for (uint32_t i = 0; i < n; ++i) {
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

    ~CandTable();

private:
    const void* mapped_ = nullptr;
    size_t size_ = 0;
    bool owns_ = false;
    uint32_t count_ = 0;
    const uint32_t* offsets_ = nullptr;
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

/* 用户权重：大常数 + log(1+count)，确保用户选过的词稳定置顶 */
float user_boost(float count) {
    return 100000.0f + std::log(1.0f + count);
}

/* ------------------------------------------------------------------ */
/* 简拼索引：声母串 -> 词（nh -> 你好），由 tools/build_abbrev.py 生成    */
/*                                                                     */
/* 文件布局：                                                           */
/*   [u32 magic 'ABBR'][u32 count][u32 offsets[count]]  按 key 字典序     */
/*   块: [u16 keylen][key][u32 n][ n x {u16 len, word, f32 weight} ]    */
/* ------------------------------------------------------------------ */

static const uint32_t kAbbrevMagic = 0x52424241u;    // 'ABBR' v1：候选无拼音
static const uint32_t kAbbrevMagicV2 = 0x32424241u;  // 'ABB2' v2：候选带连写拼音

class AbbrevTable {
public:
    bool open(const char* path);
    /* 返回词条块偏移（指向 n），没找到返回 false */
    bool find(const std::string& key, uint64_t* out_offset) const;
    bool valid() const { return base_ != nullptr && count_ > 0; }
    /* py/pylen 是该候选的完整连写拼音；v1 索引没有这个字段时为 nullptr/0 */
    void for_each(uint64_t offset,
                  const std::function<void(const char* w, uint16_t wlen, float wt,
                                           const char* py, uint16_t pylen)>& fn) const;
    ~AbbrevTable();

private:
    const char* key_at(uint32_t i, uint16_t* len) const;

    const void* base_ = nullptr;
    size_t size_ = 0;
    bool owns_ = false;
    bool has_py_ = false;    /* v2 起每个候选带拼音 */
    uint32_t count_ = 0;
    const uint32_t* offsets_ = nullptr;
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
    uint64_t off = offsets_[i];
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
            *out_offset = offsets_[mid] + 2 + len;  /* 指向候选条数 n */
            return true;
        }
        if (cmp < 0) hi = mid; else lo = mid + 1;
    }
    return false;
}

void AbbrevTable::for_each(uint64_t offset,
                           const std::function<void(const char* w, uint16_t wlen,
                                                    float wt, const char* py,
                                                    uint16_t pylen)>& fn) const {
    const char* base = (const char*)base_;
    const char* end = base + size_;
    if (base + offset > end - 4) return;
    uint32_t n = 0;
    std::memcpy(&n, base + offset, 4);
    if (n > 10000) return;
    const char* q = base + offset + 4;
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

}  // namespace

/* =================================================================== */
/* ImeEngine                                                            */
/* =================================================================== */

struct ImeEngine {
    ime::FstReader fst;
    CandTable cand;
    AbbrevTable abbrev;      /* 简拼索引，缺文件时 valid()=false，功能自动关闭 */
    ime::UserTrie user;
    std::string user_path;
    std::string user_dat;
    bool has_user_path = false;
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
}  // namespace

extern "C" {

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
    }
    /* 简拼索引是可选的：老安装包里没有 abbrev.bin 就静默降级 */
    eng->abbrev.open(AbbrevPathOf(cand_path).c_str());
    return eng;
}

IME_API int ime_query_abbrev(ImeEngine* eng, const char* abbrev,
                             int max_results, ImeCandidate* out) {
    if (!eng || !abbrev || !out || max_results <= 0) return 0;
    std::string key(abbrev);
    if (key.size() < 2 || key.size() > 12) return 0;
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
            float w = user_boost(h.count);
            int chars = 0;
            for (unsigned char c : h.word) if ((c & 0xC0) != 0x80) ++chars;
            auto it = merged.find(h.word);
            if (it == merged.end() || w > it->second.weight) {
                merged[h.word] = Merged{ w, 1, chars };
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
    std::vector<ime::QueryResult> hits;

    /* 精确匹配的候选块偏移：前缀/模糊查询时用它给完全匹配的词加权置顶。
       例：输入 kaifa，精确键 kaifa(开发) 应排在 kaifazhe(开发者) 之前。 */
    uint64_t exact_value = 0;
    bool has_exact = eng->fst.exact(py, &exact_value);

    if (mode == IME_QUERY_EXACT) {
        if (has_exact) hits.push_back({ exact_value, 0 });
    } else if (mode == IME_QUERY_FUZZY) {
        eng->fst.fuzzy(py, max_edit, &hits);
        /* 编辑距离 4/5 时命中可达数万条，逐条去候选表挖词会把耗时拖到上百毫秒。
           按距离升序只保留最近的一批：距离小的才是"手滑打错一个键"的真实意图，
           距离大的即使词频高也基本不是用户想要的结果。 */
        const size_t kFuzzyMaxHits = 6000;
        if (hits.size() > kFuzzyMaxHits) {
            std::stable_sort(hits.begin(), hits.end(),
                             [](const ime::QueryResult& a, const ime::QueryResult& b) {
                                 return a.edit_dist < b.edit_dist;
                             });
            hits.resize(kFuzzyMaxHits);
        }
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
static const int kMaxSegChars = 6;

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

/* 把所有以 partial 开头的完整音节列出来：t → ta/tai/tan/tang/tao/te/ti/... */
static void ExpandPartialSyllable(const std::string& partial,
                                  std::vector<std::string>& out) {
    size_t n = partial.size();
    for (int i = 0; i < kImeSyllableCount; ++i) {
        const char* s = kImeSyllables[i];
        if (std::strncmp(s, partial.c_str(), n) == 0) out.push_back(s);
    }
}

static int Utf8CharCount(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;   /* 只数 UTF-8 首字节 */
    }
    return n;
}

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

    /* ---- 3) 取该段的所有同字数词作为置顶候选 ---- */
    int match_len = 0;
    std::vector<ImeCandidate> words;
    if (match_k > 0) {
        match_len = (int)prefixes[match_k].size();
        const std::string& key = prefixes[match_k];
        std::vector<ImeCandidate> buf(512);
        /* 先 EXACT：本键下的全部同字数词，权重已降序 */
        int n = ime_query(eng, key.c_str(), IME_QUERY_EXACT, 0, 512, buf.data());
        for (int i = 0; i < n; ++i) {
            if (Utf8CharCount(buf[i].word) != match_k) continue;
            ImeCandidate c = buf[i];
            c.pinyin_len = match_len;
            words.push_back(c);
        }
        /* 段长 >= 2 时补前缀扩展词：打 kaifa 也能看到"开放(kaifang)"。
           单音节前缀（如 qi）的子树太大，PREFIX 要 10ms，直接跳过。 */
        if (match_k >= 2) {
            n = ime_query(eng, key.c_str(), IME_QUERY_PREFIX, 0, 512, buf.data());
            for (int i = 0; i < n; ++i) {
                if (Utf8CharCount(buf[i].word) != match_k) continue;
                ImeCandidate c = buf[i];
                c.pinyin_len = match_len;
                words.push_back(c);
            }
        }
    }
    if (words.empty()) {
        /* 连首单位都没有同字数词：退回首单位的前缀查询兜底 */
        match_k = 0;
        match_len = (int)units[0].size();
    }

    std::unordered_set<std::string> seen;
    std::vector<ImeCandidate> result;
    auto append = [&](const ImeCandidate& c) {
        if ((int)result.size() >= max_results) return;
        if (!seen.insert(c.word).second) return;
        result.push_back(c);
    };

    /* 整串没有任何词把它完整吃掉时（封航只吃了前 8 个字母 fenghang，
       末尾 ling 还悬着），多半是某个音节的字母打错/漏打了。
       此时候选顺序是：
         1) 模糊纠正命中的整词（最多 5 条，按编辑距离→权重排好）
         2) 原本的精确结果（部分词 + 单字）——用户确实想逐字打时还能用
       正常输入不会进来——kaifa→开发(5/5)、nihao→你好(5/5)、
       xianzai→现在(7/7) 都算被完整覆盖，直接给精确结果。 */
    {
        const int total = (int)std::strlen(pinyin);
        bool whole_covered = false;
        for (const auto& c : words) {
            if (c.pinyin_len == total && Utf8CharCount(c.word) >= 2) {
                whole_covered = true;
                break;
            }
        }
        if (!whole_covered) {
            /* 只要 top5：d=1/2/3 一共能命中几十个近似词，全铺出来会把
               用户真正的意图（第一个）淹掉，也挤掉后面的精确候选。 */
            const int kCorrectTop = 5;
            ImeCandidate fixed[kCorrectTop];
            const int fcn = ime_query_correct(eng, pinyin, kCorrectTop, fixed);
            for (int i = 0; i < fcn; ++i) append(fixed[i]);
        }
    }

    /* 置顶：匹配段的词 */
    for (const auto& c : words) append(c);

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
        append(c);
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
    /* 判断 s[0..len) 是否为合法音节 */
    static bool IsSyllable(const std::string& s, size_t pos, size_t len) {
        for (int i = 0; i < kImeSyllableCount; ++i) {
            const char* sy = kImeSyllables[i];
            if (std::strlen(sy) == len && s.compare(pos, len, sy) == 0) return true;
        }
        return false;
    }
};

static const SyllableIndex& GetSyllableIndex() {
    static SyllableIndex idx;
    return idx;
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
static bool SplitUnits(const std::string& pinyin, std::vector<std::string>& parts) {
    std::string clean;
    for (char c : pinyin) {
        if (c >= 'a' && c <= 'z') clean.push_back(c);
    }
    if (clean.empty()) return false;
    if (SplitRec(clean, 0, parts, 32)) return true;
    for (size_t len = clean.size() - 1; len >= 1; --len) {
        std::vector<std::string> pre;
        if (SplitRec(clean.substr(0, len), 0, pre, 32)) {
            parts = pre;
            parts.push_back(clean.substr(len));
            return true;
        }
    }
    parts.push_back(clean);
    return true;
}

}  // namespace

IME_API int ime_split_syllables(const char* pinyin,
                                char out[][32], int max_syllables) {
    if (!pinyin || !out || max_syllables <= 0) return 0;
    std::string s(pinyin);
    /* 只保留 a-z，过滤非字母 */
    std::string clean;
    for (char c : s) if (c >= 'a' && c <= 'z') clean.push_back(c);
    if (clean.empty()) return 0;

    std::vector<std::string> parts;
    if (!SplitRec(clean, 0, parts, max_syllables)) {
        /* 完全无法切分：把整串作为一个音节返回，交给调用方兜底 */
        if (max_syllables >= 1) {
            std::strncpy(out[0], clean.c_str(), 31);
            out[0][31] = '\0';
        }
        return 1;
    }
    int n = (int)parts.size();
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
    std::unordered_map<std::string, float> merged;
    for (const auto& cut : cuts) {
        std::string key;
        key.reserve(cut.size() + rest.size());
        for (const auto& s : cut) key.push_back(s[0]);
        key += rest;

        uint64_t off = 0;
        if (!eng->abbrev.find(key, &off)) continue;
        eng->abbrev.for_each(off, [&](const char* w, uint16_t wlen, float wt,
                                      const char* py, uint16_t pylen) {
            /* 没有拼音字段的 v1 索引无法校验，只能放弃混拼 */
            if (!py || pylen <= pre_len) return;
            /* 词的拼音必须以这段全拼原样开头，否则它不是"前几个字打全拼"：
               beij 折成简拼 bj，索引里还有"比较"(bijiao)，靠这一条筛掉。 */
            if (py[0] != prefix[0] ||
                std::memcmp(py, prefix.data(), pre_len) != 0) {
                return;
            }
            std::string word(w, wlen);
            auto it = merged.find(word);
            if (it == merged.end() || wt > it->second) merged[word] = wt;
        });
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
        out[i].is_user = 0;
        /* 混拼一次吃掉整个输入：fenghl 选"风火轮"后没有剩余字母可继续拼 */
        out[i].pinyin_len = (int)in.size();
    }
    return n;
}

IME_API int ime_query_correct(ImeEngine* eng, const char* input,
                              int max_results, ImeCandidate* out) {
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

    /* 切音节，同时判断"这是打错了字"还是"还在打字"：
       - 全部单位都是完整音节      → 打错（fenghangling：三个音节都对，就是漏了 u）
       - 末尾单位不完整但它不是任何音节的前缀 → 打错（beijng 的 jng、renmmin 的 mmin）
       - 末尾单位是音节前缀（fenghangl 的 l 可以长成 ling）→ 还在打字，不纠正 */
    std::vector<std::string> units;
    SplitUnits(py, units);
    if (units.size() < 2 || units.size() > 6) return 0;
    for (size_t i = 0; i < units.size(); ++i) {
        if (IsWholeSyllable(units[i])) continue;
        if (i + 1 != units.size()) return 0;      /* 只有末尾允许不完整 */
        std::vector<std::string> expand;
        ExpandPartialSyllable(units[i], expand);
        if (!expand.empty()) return 0;            /* 能长大 = 正在输入 */
    }
    const int want_chars = (int)units.size();

    struct Pick { std::string word; float weight; int dist; };
    std::vector<Pick> picked;
    /* 距离从 1 递进：d=1 覆盖"漏打/多打/打错一个字母"（实测 8~35 us），
       d=2 覆盖"错两个字母 / 相邻两键换位"（0.1~0.5 ms），
       d=3 只在完全打不出东西时兜底（1~3 ms）。前一级有结果就不再往下试。 */
    for (int k = 1; k <= 3 && picked.empty(); ++k) {
        std::vector<ime::QueryResult> hits;
        eng->fst.fuzzy(py, k, &hits);
        for (const auto& h : hits) {
            float d = (float)h.edit_dist;
            float decay = 1.0f / (1.0f + d * d);
            eng->cand.for_each(h.value, [&](const char* w, uint16_t len, float wt) {
                /* 词的字数必须等于音节数：3 音节只收 3 字词。
                   少了这条，fenghangling 会被"分光镜/凤凰亭"这类 2~3 字杂项塞满。 */
                int chars = 0;
                for (uint16_t i = 0; i < len; ++i) {
                    if (((unsigned char)w[i] & 0xC0) != 0x80) ++chars;
                }
                if (chars != want_chars) return;
                picked.push_back(Pick{ std::string(w, len), wt * decay, h.edit_dist });
            });
        }
    }
    if (picked.empty()) return 0;

    /* 距离近的优先；同距离按衰减后权重。同词只留最强的一条。 */
    std::sort(picked.begin(), picked.end(), [](const Pick& a, const Pick& b) {
        if (a.dist != b.dist) return a.dist < b.dist;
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
        /* 纠正命中是"整词"：选中后吃掉整串输入 */
        out[n].pinyin_len = (int)py.size();
        ++n;
    }
    return n;
}

IME_API void ime_learn(ImeEngine* eng, const char* pinyin,
                       const char* word, float delta) {
    if (!eng || !pinyin || !word || delta <= 0) return;
    std::string py(pinyin), w(word);
    eng->user.Add(py, w, delta);
}

IME_API const char* ime_last_error(void) {
    return g_last_error.c_str();
}

IME_API void ime_close(ImeEngine* eng) {
    delete eng;
}

}  // extern "C"

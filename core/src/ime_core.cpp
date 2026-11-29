#include "ime_core.h"
#include "ime_fst.h"
#include "ime_syllables.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <sstream>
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
    std::vector<CandEntry> get(uint64_t offset) const;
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

std::vector<CandEntry> CandTable::get(uint64_t offset) const {
    std::vector<CandEntry> out;
    if (!mapped_ || offset >= size_) return out;
    const char* base = (const char*)mapped_;
    const uint32_t* p = (const uint32_t*)(base + offset);
    if ((const char*)p + 4 > base + size_) return out;
    uint32_t n = *p;
    if (n > 10000) return out;
    const char* q = (const char*)(p + 1);
    for (uint32_t i = 0; i < n; ++i) {
        if (q + 2 > base + size_) break;
        uint16_t len = *(const uint16_t*)q;
        q += 2;
        if (q + len + 4 > base + size_) break;
        std::string word(q, len);
        q += len;
        float w;
        std::memcpy(&w, q, 4);
        q += 4;
        out.push_back({ word, w });
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* 用户词频：本地 UTF-8 文本，每行 "拼音<TAB>词<TAB>次数"                */
/* ------------------------------------------------------------------ */

typedef std::unordered_map<std::string, std::unordered_map<std::string, float>>
    UserDict;

bool load_user_dict(const char* path, UserDict* dict) {
    if (!path) return true;
    std::ifstream f(path);
    if (!f) return true;   /* 不存在是正常的 */
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string py, word, cnt;
        if (!std::getline(ss, py, '\t')) continue;
        if (!std::getline(ss, word, '\t')) continue;
        if (!std::getline(ss, cnt, '\t')) continue;
        float c = std::atof(cnt.c_str());
        if (c <= 0) continue;
        (*dict)[py][word] += c;
    }
    return true;
}

bool append_user_record(const char* path, const std::string& py,
                        const std::string& word, float delta) {
    if (!path) return false;
    std::ofstream f(path, std::ios::app);
    if (!f) return false;
    f << py << "\t" << word << "\t" << delta << "\n";
    return f.good();
}

/* 用户权重：大常数 + log(1+count)，确保用户选过的词稳定置顶 */
float user_boost(float count) {
    return 100000.0f + std::log(1.0f + count);
}

}  // namespace

/* =================================================================== */
/* ImeEngine                                                            */
/* =================================================================== */

struct ImeEngine {
    ime::FstReader fst;
    CandTable cand;
    UserDict user;
    std::string user_path;
    bool has_user_path = false;
};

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
        load_user_dict(user_path, &eng->user);
    }
    return eng;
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
    } else {
        eng->fst.prefix(py, &hits);
    }

    /* 合并：同词去重，用户权重覆盖默认权重 */
    struct Merged {
        float weight;
        int is_user;
    };
    std::unordered_map<std::string, Merged> merged;

    for (const auto& hit : hits) {
        auto entries = eng->cand.get(hit.value);
        /* 模糊命中按编辑距离衰减一点，精确/前缀不衰减 */
        float decay = 1.0f;
        if (mode == IME_QUERY_FUZZY && hit.edit_dist > 0) {
            decay = 1.0f / (1.0f + (float)hit.edit_dist);
        }
        /* 来自精确拼音块的候选：加一个大常数置顶。
           用 e.weight 本身不加常数，而是靠这个 boost，保证
           "开发"(kaifa 精确) 排在 "开发者"(kaifazhe 前缀) 前面。 */
        bool from_exact = has_exact && hit.value == exact_value;
        for (const auto& e : entries) {
            auto it = merged.find(e.word);
            float w = e.weight * decay + (from_exact ? 10000.0f : 0.0f);
            if (it == merged.end()) {
                merged[e.word] = { w, 0 };
            } else if (w > it->second.weight) {
                it->second.weight = w;
            }
        }
    }

    /* 用户词频覆盖（按完整拼音键查） */
    auto uit = eng->user.find(py);
    if (uit != eng->user.end()) {
        for (const auto& kv : uit->second) {
            merged[kv.first] = { user_boost(kv.second), 1 };
        }
    }

    /* 排序：权重降序，同权重按词升序保证稳定 */
    std::vector<std::pair<std::string, Merged>> vec(merged.begin(), merged.end());
    std::sort(vec.begin(), vec.end(),
              [](const std::pair<std::string, Merged>& a,
                 const std::pair<std::string, Merged>& b) {
                  if (a.second.weight != b.second.weight)
                      return a.second.weight > b.second.weight;
                  return a.first < b.first;
              });

    int n = (int)std::min((size_t)max_results, vec.size());
    for (int i = 0; i < n; ++i) {
        const std::string& word = vec[i].first;
        std::strncpy(out[i].word, word.c_str(), sizeof(out[i].word) - 1);
        out[i].word[sizeof(out[i].word) - 1] = '\0';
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

    /* "匹配"的判据是字数，不是拼音完全相等：
         went  → 二字词 问题(wenti) / 问陶(wentao) 都算匹配
         kaifa → 二字词 开发；yiran → 二字词 依然
       对每个前缀长度 k，用 PREFIX 查询并只保留恰好 k 个汉字的词。
       不能单纯取最长：youwen 的 优文 弱于 you 的 有，应出 you 的单字。
       规则：从长到短取第一个 top_w[k] >= top_w[1] * 0.75。 */
    std::vector<std::string> prefixes(nunit + 1);
    std::vector<std::vector<ImeCandidate>> groups(nunit + 1);
    std::vector<float> top_w(nunit + 1, 0.0f);
    for (int k = 1; k <= nunit; ++k) {
        std::string p;
        for (int i = 0; i < k; ++i) p += units[i];
        prefixes[k] = p;
        std::vector<ImeCandidate> buf(512);
        int n = ime_query(eng, p.c_str(), IME_QUERY_PREFIX, 0, 512, buf.data());
        for (int i = 0; i < n; ++i) {
            if (Utf8CharCount(buf[i].word) != k) continue;
            ImeCandidate c = buf[i];
            c.pinyin_len = (int)p.size();
            groups[k].push_back(c);
        }
        if (!groups[k].empty()) {
            /* ime_query 给精确块加 10000 置顶常数，比较时扣掉 */
            float w = groups[k][0].weight;
            top_w[k] = w > 10000.0f ? w - 10000.0f : w;
        }
    }

    float threshold = top_w[1] * 0.75f;
    int match_k = 0;
    for (int k = nunit; k >= 1; --k) {
        if (!groups[k].empty() && top_w[k] >= threshold) { match_k = k; break; }
    }
    int match_len = 0;
    std::vector<ImeCandidate> words;
    if (match_k > 0) {
        match_len = (int)prefixes[match_k].size();
        words = groups[match_k];
    } else {
        /* 连首个单位都没有匹配词：用首个单位的前缀查询兜底 */
        match_k = 1;
        match_len = (int)prefixes[1].size();
        std::vector<ImeCandidate> buf(256);
        int n = ime_query(eng, prefixes[1].c_str(), IME_QUERY_PREFIX, 0, 256, buf.data());
        for (int i = 0; i < n; ++i) {
            if (Utf8CharCount(buf[i].word) != 1) continue;
            ImeCandidate c = buf[i];
            c.pinyin_len = match_len;
            words.push_back(c);
        }
    }

    std::unordered_set<std::string> seen;
    std::vector<ImeCandidate> result;
    auto append = [&](const ImeCandidate& c) {
        if ((int)result.size() >= max_results) return;
        if (!seen.insert(c.word).second) return;
        result.push_back(c);
    };

    /* 1) 匹配字数的前缀词：置顶，选中后消耗匹配前缀的拼音 */
    for (const auto& c : words) append(c);

    /* 2) 最后追加首个音节单位的单字列表 */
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

IME_API void ime_learn(ImeEngine* eng, const char* pinyin,
                       const char* word, float delta) {
    if (!eng || !pinyin || !word || delta <= 0) return;
    std::string py(pinyin), w(word);
    eng->user[py][w] += delta;
    if (eng->has_user_path) {
        append_user_record(eng->user_path.c_str(), py, w, delta);
    }
}

IME_API const char* ime_last_error(void) {
    return g_last_error.c_str();
}

IME_API void ime_close(ImeEngine* eng) {
    delete eng;
}

}  // extern "C"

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
    }
    return n;
}

namespace {
/* 拼音能否完整切成合法音节；能则填充 parts 并返回 true。
 * 定义在后面与 SplitRec 一起实现，这里先声明给 ime_query_phrase 用。 */
static bool SplitFull(const std::string& pinyin, std::vector<std::string>& parts);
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

    /* 词候选只取与"完美匹配字数"等长的词：输入两个音节就只显示二字词，
       不出现"开发者"这类三字以上的词。拼音还没切完整时（如 kaif）不限制，
       避免打字中途候选闪烁。单字候选另行追加在词候选之后。 */
    std::vector<std::string> syllables;
    bool full = SplitFull(pinyin, syllables);
    int target_chars = full ? (int)syllables.size() : 0;
    auto word_len_ok = [&](const char* word) {
        return target_chars == 0 || Utf8CharCount(word) == target_chars;
    };

    /* 用 PREFIX 查询拿全部候选：ime_query 内部已给精确拼音块的词加 boost 置顶。
       这样 kaifa→开发 会排在 楷法 前面，与逐字/普通查询保持一致。 */
    std::vector<ImeCandidate> all(512);
    int pn = ime_query(eng, pinyin, IME_QUERY_PREFIX, 0, 512, all.data());

    /* 用 EXACT 确定"哪些词属于完美匹配"（完整拼音直接对应） */
    std::vector<ImeCandidate> exact_buf(256);
    int en = ime_query(eng, pinyin, IME_QUERY_EXACT, 0, 256, exact_buf.data());
    std::vector<std::string> exact_words;
    for (int i = 0; i < en; ++i) exact_words.push_back(exact_buf[i].word);

    auto is_exact = [&](const char* w) {
        for (const auto& ew : exact_words) if (ew == w) return true;
        return false;
    };

    std::unordered_set<std::string> seen;
    std::vector<ImeCandidate> result;
    auto append = [&](const ImeCandidate& c) {
        if ((int)result.size() >= max_results) return;
        if (!seen.insert(c.word).second) return;
        result.push_back(c);
    };

    /* 1) 完美匹配词：按 PREFIX 结果的顺序（已 boost 置顶） */
    for (int i = 0; i < pn; ++i) {
        if (is_exact(all[i].word) && word_len_ok(all[i].word)) append(all[i]);
    }

    /* 2) 同字数的前缀词（非完美匹配）：按权重取前 3，排在完美匹配之后 */
    int same_len_added = 0;
    for (int i = 0; i < pn && same_len_added < 3; ++i) {
        if (is_exact(all[i].word)) continue;
        if (target_chars <= 1) continue;              /* 单字走第 3 步 */
        if (Utf8CharCount(all[i].word) != target_chars) continue;
        append(all[i]);
        ++same_len_added;
    }

    /* 3) 词候选后面追加单字列表：用第一个音节的精确查询，
       例如 kaifa → 开发 / 开饭 … / 开 / 凯 / 慨 … */
    if (full && !syllables.empty()) {
        std::vector<ImeCandidate> first(256);
        int fn = ime_query(eng, syllables[0].c_str(), IME_QUERY_EXACT, 0, 256, first.data());
        for (int i = 0; i < fn; ++i) {
            if (Utf8CharCount(first[i].word) != 1) continue;
            append(first[i]);
        }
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

/* 若能完整切分成合法音节，返回 true 并填充 parts；否则 false。 */
static bool SplitFull(const std::string& pinyin, std::vector<std::string>& parts) {
    std::string clean;
    for (char c : pinyin) {
        if (c >= 'a' && c <= 'z') clean.push_back(c);
    }
    if (clean.empty()) return false;
    return SplitRec(clean, 0, parts, 32);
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

#include "ime_core.h"
#include "ime_fst.h"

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

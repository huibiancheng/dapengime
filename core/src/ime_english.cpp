#include "ime_english.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sys/stat.h>

namespace ime {
namespace {

/* 权重折算：与中文词典同量级（10000 + log10(freq)*100），再减 30 作为
   混输惩罚——同一输入中英文同屏时中文优先；纯英文输入没有中文候选，
   惩罚不影响英文内部的相对顺序。 */
const float kWeightBase = 10000.0f;
const float kWeightPenalty = 30.0f;

/* 前缀区间扫描上限：纯 a-z 两字母以上的区间最多几千条，8192 纯防御 */
const size_t kMaxScan = 8192;

bool ReadU16(std::istream& in, uint16_t* v) {
    unsigned char b[2];
    if (!in.read(reinterpret_cast<char*>(b), 2)) return false;
    *v = static_cast<uint16_t>(b[0] | (b[1] << 8));
    return true;
}

bool ReadU32(std::istream& in, uint32_t* v) {
    unsigned char b[4];
    if (!in.read(reinterpret_cast<char*>(b), 4)) return false;
    *v = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
         (static_cast<uint32_t>(b[2]) << 16) |
         (static_cast<uint32_t>(b[3]) << 24);
    return true;
}

}  // namespace

bool EngIndex::StatPath(const std::string& path, long long* size,
                        long long* mtime) {
    struct stat st;
    std::memset(&st, 0, sizeof(st));
    if (stat(path.c_str(), &st) != 0) return false;
    *size = static_cast<long long>(st.st_size);
    *mtime = static_cast<long long>(st.st_mtime);
    return true;
}

bool EngIndex::load() {
    words_.clear();
    loaded_ = false;
    active_ = -1;
    stat_size_ = -1;
    stat_mtime_ = -1;
    for (size_t i = 0; i < paths_.size(); ++i) {
        if (LoadOne(paths_[i], static_cast<int>(i))) return true;
    }
    return false;
}

bool EngIndex::load(const std::string& path) {
    paths_.clear();
    if (!path.empty()) paths_.push_back(path);
    return load();
}

/* 载入单个候选文件；成功置 loaded_/active_ 并记录签名。
   失败保持清空状态（功能自动关），由调用方决定要不要试下一个候选。 */
bool EngIndex::LoadOne(const std::string& path, int idx) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return false;

    char magic[8];
    if (!in.read(magic, 8) || std::memcmp(magic, "DPENG001", 8) != 0) {
        return false;
    }

    uint32_t count = 0;
    /* 上限 50 万：全量词表（dwyl 37 万 + 真实词频覆盖）约 37 万词；
       留余量防脏文件。37 万词解析+防御排序约几十毫秒，仅 ime_open 一次。 */
    if (!ReadU32(in, &count) || count == 0 || count > 500000) return false;
    std::vector<Entry> words;
    words.reserve(count);

    for (uint32_t i = 0; i < count; ++i) {
        uint16_t len = 0;
        if (!ReadU16(in, &len) || len == 0 || len > 32) return false;
        Entry e{};
        e.word.resize(len);
        if (!in.read(&e.word[0], len)) return false;
        for (char c : e.word) {
            if (c < 'a' || c > 'z') return false;   /* 只认纯小写词 */
        }
        if (!ReadU32(in, &e.per_million)) return false;
        words.push_back(std::move(e));
    }
    if (words.empty()) return false;

    /* 构建器保证升序；这里再排一次防御脏文件（3 万词排序不到 1ms） */
    std::sort(words.begin(), words.end(),
              [](const Entry& a, const Entry& b) { return a.word < b.word; });
    words_ = std::move(words);

    /* 记录文件签名，供 ensure_fresh 比对 */
    long long sz = 0, mt = 0;
    if (!StatPath(path, &sz, &mt)) return false;
    stat_size_ = sz;
    stat_mtime_ = mt;
    active_ = idx;
    loaded_ = true;
    return true;
}

void EngIndex::ensure_fresh() {
    if (paths_.empty()) return;

    /* 按优先级收存在的候选 */
    std::vector<int> existing;
    std::vector<long long> esz, emt;
    for (size_t i = 0; i < paths_.size(); ++i) {
        long long sz = 0, mt = 0;
        if (StatPath(paths_[i], &sz, &mt)) {
            existing.push_back(static_cast<int>(i));
            esz.push_back(sz);
            emt.push_back(mt);
        }
    }
    if (existing.empty()) {
        /* 全部被删（卸载词库）：立即停用 */
        if (loaded_) {
            words_.clear();
            loaded_ = false;
            active_ = -1;
            stat_size_ = -1;
            stat_mtime_ = -1;
        }
        return;
    }
    /* 当前生效文件没变：不用动 */
    if (loaded_ && active_ == existing[0] &&
        esz[0] == stat_size_ && emt[0] == stat_mtime_) {
        return;
    }
    /* 换了文件或文件被更新：按优先级逐个试，装不出来的跳过 */
    words_.clear();
    loaded_ = false;
    active_ = -1;
    stat_size_ = -1;
    stat_mtime_ = -1;
    for (size_t k = 0; k < existing.size(); ++k) {
        if (LoadOne(paths_[existing[k]], existing[k])) return;
    }
}

int EngIndex::query(const char* prefix, int max_results,
                    ImeCandidate* out) const {
    if (!prefix || !*prefix || max_results <= 0 || !out || words_.empty()) {
        return 0;
    }

    std::string q(prefix);
    for (char& c : q) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c < 'a' || c > 'z') return 0;   /* 含非字母一律不匹配 */
    }

    /* 二分找前缀区间起点：words_ 升序，第一个 >= q 的位置 */
    auto first = std::lower_bound(
        words_.begin(), words_.end(), q,
        [](const Entry& e, const std::string& v) { return e.word < v; });

    std::vector<const Entry*> hits;
    for (auto it = first; it != words_.end() && hits.size() < kMaxScan; ++it) {
        if (it->word.compare(0, q.size(), q) != 0) break;   /* 区间结束 */
        hits.push_back(&(*it));
    }
    if (hits.empty()) return 0;

    /* 词频降序（stable：同频保持字母序） */
    std::stable_sort(hits.begin(), hits.end(),
                     [](const Entry* a, const Entry* b) {
                         return a->per_million > b->per_million;
                     });

    const int n = std::min(max_results, static_cast<int>(hits.size()));
    for (int i = 0; i < n; ++i) {
        const Entry& e = *hits[static_cast<size_t>(i)];
        std::memset(&out[i], 0, sizeof(out[i]));
        std::strncpy(out[i].word, e.word.c_str(), sizeof(out[i].word) - 1);
        const float f = static_cast<float>(e.per_million);
        out[i].weight = kWeightBase +
                        std::log10(f > 1.0f ? f : 1.0f) * 100.0f -
                        kWeightPenalty;
        out[i].is_user = 0;
        out[i].pinyin_len = static_cast<int>(
            std::min(e.word.size(), q.size()));
    }
    return n;
}

bool EngIndex::HasWord(const std::string& word, uint32_t* freq) const {
    if (!loaded_ || word.empty()) return false;
    /* words_ 全表升序：二分找第一个 >= word 的位置，比对是否精确相等 */
    auto it = std::lower_bound(
        words_.begin(), words_.end(), word,
        [](const Entry& e, const std::string& v) { return e.word < v; });
    if (it != words_.end() && it->word == word) {
        if (freq) *freq = it->per_million;
        return true;
    }
    return false;
}

}  // namespace ime
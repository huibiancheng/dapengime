#include "ime_fst.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <utility>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace ime {

static inline uint32_t fnv1a(const char* p, size_t n);

/* ================================================================== */
/* FstBuilder                                                          */
/* ================================================================== */

void FstBuilder::insert(const std::string& key) {
    if (key.empty()) return;
    int cur = 0;
    for (unsigned char ch : key) {
        auto it = nodes_[cur].arcs.find((uint8_t)ch);
        if (it == nodes_[cur].arcs.end()) {
            int next = (int)nodes_.size();
            nodes_.push_back(BuildNode{});
            nodes_[cur].arcs[(uint8_t)ch] = next;
            cur = next;
        } else {
            cur = it->second;
        }
    }
    nodes_[cur].is_final = true;
}

FstBuilder::MinResult FstBuilder::minimize() const {
    std::vector<uint32_t> canon(nodes_.size(), 0);
    /* 签名只含 is_final + 转移，不含任何 value */
    struct TmpState {
        bool is_final;
        std::vector<std::pair<uint8_t, uint32_t>> arcs;
    };
    std::vector<TmpState> tmp;
    std::map<std::string, uint32_t> sig_to_canon;

    std::function<uint32_t(int)> visit = [&](int id) -> uint32_t {
        TmpState ts;
        ts.is_final = nodes_[id].is_final;
        std::string sig = ts.is_final ? "f1" : "f0";
        for (const auto& kv : nodes_[id].arcs) {
            uint32_t cc = visit(kv.second);
            ts.arcs.push_back({ kv.first, cc });
        }
        for (const auto& a : ts.arcs) {
            sig += "|" + std::to_string((int)a.first) + ":" + std::to_string(a.second);
        }
        auto it = sig_to_canon.find(sig);
        if (it != sig_to_canon.end()) {
            canon[id] = it->second;
            return canon[id];
        }
        uint32_t nid = (uint32_t)tmp.size();
        sig_to_canon[sig] = nid;
        tmp.push_back(ts);
        canon[id] = nid;
        return nid;
    };

    MinResult res;
    res.start = visit(0);
    res.states.resize(tmp.size());
    uint32_t cursor = 0;
    for (uint32_t i = 0; i < tmp.size(); ++i) {
        FstState& ds = res.states[i];
        ds.arcs_begin = cursor;
        ds.arcs_count = (uint32_t)tmp[i].arcs.size();
        ds.is_final = tmp[i].is_final ? 1 : 0;
        for (const auto& a : tmp[i].arcs) {
            FstArc da;
            da.label = a.first;
            da._pad[0] = da._pad[1] = da._pad[2] = 0;
            da.target = a.second;
            res.arcs.push_back(da);
        }
        cursor += ds.arcs_count;
    }
    return res;
}

bool FstBuilder::save(const char* fst_path, const char* keys_path,
                      const std::vector<std::pair<std::string, uint64_t>>& values) {
    MinResult r = minimize();

    /* 写 base.fst */
    {
        std::ofstream f(fst_path, std::ios::binary);
        if (!f) return false;
        FstHeader h;
        h.magic = kFstMagic;
        h.version = kFstVersion;
        h.num_states = (uint32_t)r.states.size();
        h.num_arcs = (uint32_t)r.arcs.size();
        h.start_state = r.start;
        h.reserved = 0;
        f.write((const char*)&h, sizeof(h));
        if (!r.states.empty())
            f.write((const char*)r.states.data(), sizeof(FstState) * r.states.size());
        if (!r.arcs.empty())
            f.write((const char*)r.arcs.data(), sizeof(FstArc) * r.arcs.size());
        if (!f.good()) return false;
    }

    /* 写 keys.bin：哈希槽在构建期算好，运行期 mmap 后直接查 */
    {
        std::ofstream f(keys_path, std::ios::binary);
        if (!f) return false;
        uint32_t n = (uint32_t)values.size();
        size_t cap = 1;
        while (cap < (size_t)n + (size_t)n / 2 + 1) cap <<= 1;
        std::vector<uint32_t> slots(cap, 0);
        uint32_t mask = (uint32_t)(cap - 1);
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t h = fnv1a(values[i].first.data(), values[i].first.size()) & mask;
            while (slots[h] != 0) h = (h + 1) & mask;
            slots[h] = i + 1;
        }

        uint32_t hdr[4] = { kKeysMagic, kKeysVersion,
                            (uint32_t)cap, n };
        f.write((const char*)hdr, sizeof(hdr));
        f.write((const char*)slots.data(), sizeof(uint32_t) * cap);

        std::vector<uint32_t> offsets(n);
        uint32_t cursor = 0;
        for (uint32_t i = 0; i < n; ++i) {
            offsets[i] = cursor;
            cursor += 2 + (uint32_t)values[i].first.size() + 8;
        }
        f.write((const char*)offsets.data(), 4 * n);
        for (const auto& kv : values) {
            uint16_t len = (uint16_t)std::min<size_t>(kv.first.size(), 65535);
            f.write((const char*)&len, 2);
            f.write(kv.first.data(), len);
            f.write((const char*)&kv.second, 8);
        }
        if (!f.good()) return false;
    }
    return true;
}

/* ================================================================== */
/* FstReader                                                           */
/* ================================================================== */

void FstReader::reset() {
    if (mapped_ && owns_mapping_) {
#ifdef _WIN32
        UnmapViewOfFile(mapped_);
#else
        munmap((void*)mapped_, mapped_size_);
#endif
    }
    if (keys_base_ && owns_keys_) {
#ifdef _WIN32
        UnmapViewOfFile(keys_base_);
#else
        munmap((void*)keys_base_, keys_size_);
#endif
    }
    mapped_ = nullptr; mapped_size_ = 0;
    header_ = nullptr; states_ = nullptr; arcs_ = nullptr;
    owns_mapping_ = false;
    keys_base_ = nullptr; keys_size_ = 0; key_count_ = 0;
    key_offsets_ = nullptr; key_blob_ = nullptr; owns_keys_ = false;
    hash_slots_.clear();
    hash_slots_.shrink_to_fit();
    hash_slots_ptr_ = nullptr;
    hash_mask_ = 0;
}

FstReader::~FstReader() { reset(); }

static bool map_file_ro(const char* path, const void** out_base,
                        size_t* out_size, bool* out_own, const char** err) {
    *out_base = nullptr; *out_size = 0; *out_own = false;
#ifdef _WIN32
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { *err = "CreateFile 失败"; return false; }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(file, &sz) || sz.QuadPart == 0) {
        CloseHandle(file); *err = "文件为空"; return false;
    }
    HANDLE map = CreateFileMappingA(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!map) { *err = "CreateFileMapping 失败"; return false; }
    void* base = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(map);
    if (!base) { *err = "MapViewOfFile 失败"; return false; }
    *out_base = base; *out_size = (size_t)sz.QuadPart; *out_own = true;
#else
    int fd = ::open(path, O_RDONLY);
    if (fd < 0) { *err = "open 失败"; return false; }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        ::close(fd); *err = "文件为空"; return false;
    }
    void* base = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (base == MAP_FAILED) { *err = "mmap 失败"; return false; }
    *out_base = base; *out_size = (size_t)st.st_size; *out_own = true;
#endif
    return true;
}

bool FstReader::open_memory(const void* fst_data, size_t fst_size,
                            const void* keys_data, size_t keys_size) {
    reset();
    if (!fst_data || fst_size < sizeof(FstHeader)) return false;
    const FstHeader* h = (const FstHeader*)fst_data;
    if (h->magic != kFstMagic || h->version != kFstVersion) return false;

    size_t need = sizeof(FstHeader)
                + sizeof(FstState) * h->num_states
                + sizeof(FstArc) * h->num_arcs;
    if (fst_size < need) return false;

    if (!keys_data || keys_size < 8) return false;

    const uint32_t* head = (const uint32_t*)keys_data;
    if (head[0] == kKeysMagic) {
        /* v2：magic/version/hash_cap/count + 槽数组 + 偏移数组 + blob */
        if (keys_size < 16) return false;
        uint32_t version = head[1];
        uint32_t cap     = head[2];
        uint32_t n       = head[3];
        if (version != kKeysVersion || cap == 0 || (cap & (cap - 1)) != 0) return false;
        if (n > (1u << 26)) return false;
        size_t need = 16 + (size_t)cap * 4 + (size_t)n * 4;
        if (keys_size < need) return false;

        mapped_ = fst_data; mapped_size_ = fst_size; header_ = h;
        states_ = (const FstState*)((const char*)fst_data + sizeof(FstHeader));
        arcs_ = (const FstArc*)((const char*)states_ + sizeof(FstState) * h->num_states);
        owns_mapping_ = false;

        keys_base_ = keys_data; keys_size_ = keys_size;
        key_count_ = n;
        hash_slots_ptr_ = head + 4;
        hash_mask_ = cap - 1;
        key_offsets_ = (const uint32_t*)((const char*)keys_data + 16 + (size_t)cap * 4);
        key_blob_ = (const char*)key_offsets_ + (size_t)n * 4;
        owns_keys_ = false;
        return true;
    }

    /* v1：无 magic，首 u32 就是 count；只能启动时重建哈希 */
    uint32_t n = head[0];
    if (n > (1u << 26)) return false;
    if (keys_size < 8 + (size_t)n * 4) return false;

    mapped_ = fst_data; mapped_size_ = fst_size; header_ = h;
    states_ = (const FstState*)((const char*)fst_data + sizeof(FstHeader));
    arcs_ = (const FstArc*)((const char*)states_ + sizeof(FstState) * h->num_states);
    owns_mapping_ = false;

    keys_base_ = keys_data; keys_size_ = keys_size;
    key_count_ = n;
    key_offsets_ = (const uint32_t*)((const char*)keys_data + 4);
    key_blob_ = (const char*)key_offsets_ + n * 4;
    owns_keys_ = false;
    build_key_index();
    return true;
}

bool FstReader::open(const char* fst_path, const char* keys_path) {
    reset();
    const char* err = nullptr;
    const void* fb = nullptr; size_t fs = 0; bool fo = false;
    const void* kb = nullptr; size_t ks = 0; bool ko = false;
    if (!map_file_ro(fst_path, &fb, &fs, &fo, &err)) return false;
    if (!map_file_ro(keys_path, &kb, &ks, &ko, &err)) {
        if (fo) {
#ifdef _WIN32
            UnmapViewOfFile((void*)fb);
#else
            munmap((void*)fb, fs);
#endif
        }
        return false;
    }
    if (!open_memory(fb, fs, kb, ks)) {
        if (fo) {
#ifdef _WIN32
            UnmapViewOfFile((void*)fb);
#else
            munmap((void*)fb, fs);
#endif
        }
        if (ko) {
#ifdef _WIN32
            UnmapViewOfFile((void*)kb);
#else
            munmap((void*)kb, ks);
#endif
        }
        return false;
    }
    owns_mapping_ = fo;
    owns_keys_ = ko;
    if (!hash_slots_ptr_ && hash_slots_.empty()) build_key_index();
    return true;
}

const FstState* FstReader::state(uint32_t id) const {
    if (!header_ || id >= header_->num_states) return nullptr;
    return states_ + id;
}

const FstArc* FstReader::arc(uint32_t idx) const {
    if (!header_ || idx >= header_->num_arcs) return nullptr;
    return arcs_ + idx;
}

std::string FstReader::key_at(uint32_t i) const {
    if (i >= key_count_) return std::string();
    uint32_t off = key_offsets_[i];
    const char* p = key_blob_ + off;
    if (p + 2 > key_blob_ + keys_size_) return std::string();
    uint16_t len = *(const uint16_t*)p;
    p += 2;
    if (p + len > key_blob_ + keys_size_) return std::string();
    return std::string(p, len);
}

static inline uint32_t fnv1a(const char* p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint8_t)p[i];
        h *= 16777619u;
    }
    return h;
}

void FstReader::build_key_index() {
    if (key_count_ == 0 || !key_offsets_ || !key_blob_ || keys_size_ == 0) return;
    size_t cap = 1;
    while (cap < (size_t)key_count_ * 2) cap <<= 1;
    hash_slots_.assign(cap, 0);
    hash_mask_ = (uint32_t)(cap - 1);
    const char* kend = key_blob_ + keys_size_;
    for (uint32_t i = 0; i < key_count_; ++i) {
        const char* p = key_blob_ + key_offsets_[i];
        if (p + 2 > kend) continue;
        uint16_t len = *(const uint16_t*)p;
        if (p + 2 + len > kend) continue;
        uint32_t h = fnv1a(p + 2, len) & hash_mask_;
        while (hash_slots_[h] != 0) h = (h + 1) & hash_mask_;
        hash_slots_[h] = i + 1;
    }
}

uint64_t FstReader::lookup(const std::string& key) const {
    if (key_count_ == 0) return 0;
    const uint32_t* slots = hash_slots_ptr_
                                ? hash_slots_ptr_
                                : (hash_slots_.empty() ? nullptr : hash_slots_.data());
    if (!slots) return lookup_binary(key);
    const char* kb = key_blob_;
    const char* kend = kb + keys_size_;
    const size_t m = key.size();
    uint32_t h = fnv1a(key.data(), m) & hash_mask_;
    for (uint32_t probes = 0; probes <= hash_mask_; ++probes) {
        uint32_t slot = slots[h];
        if (slot == 0) return 0;
        const char* p = kb + key_offsets_[slot - 1];
        if (p + 2 <= kend) {
            uint16_t len = *(const uint16_t*)p;
            if (len == m && std::memcmp(p + 2, key.data(), m) == 0) {
                uint64_t v;
                std::memcpy(&v, p + 2 + len, 8);
                return v;
            }
        }
        h = (h + 1) & hash_mask_;
    }
    return 0;
}

uint64_t FstReader::lookup_binary(const std::string& key) const {
    if (key_count_ == 0) return 0;
    uint32_t lo = 0, hi = key_count_;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        std::string k = key_at(mid);
        if (k < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= key_count_) return 0;
    if (key_at(lo) != key) return 0;
    const char* p = key_blob_ + key_offsets_[lo];
    uint16_t len = *(const uint16_t*)p;
    uint64_t v;
    std::memcpy(&v, p + 2 + len, 8);
    return v;
}

bool FstReader::walk(const std::string& key, uint32_t* out_state) const {
    if (!header_) return false;
    uint32_t cur = header_->start_state;
    for (unsigned char ch : key) {
        const FstState* st = state(cur);
        if (!st) return false;
        bool found = false;
        for (uint32_t i = 0; i < st->arcs_count; ++i) {
            const FstArc* a = arc(st->arcs_begin + i);
            if (!a) return false;
            if (a->label == (uint8_t)ch) {
                cur = a->target;
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    *out_state = cur;
    return true;
}

bool FstReader::exact(const std::string& key, uint64_t* out_value) const {
    uint32_t node = 0;
    if (!walk(key, &node)) return false;
    const FstState* st = state(node);
    if (!st || !st->is_final) return false;
    uint64_t v = lookup(key);
    if (v == 0) return false;
    if (out_value) *out_value = v;
    return true;
}

void FstReader::collect(uint32_t node, const std::string& path,
                        std::vector<std::string>* out) const {
    std::vector<std::pair<uint32_t, std::string>> stack;
    stack.push_back({ node, path });
    while (!stack.empty()) {
        auto item = stack.back();
        stack.pop_back();
        const FstState* st = state(item.first);
        if (!st) continue;
        if (st->is_final) out->push_back(item.second);
        for (uint32_t i = 0; i < st->arcs_count; ++i) {
            const FstArc* a = arc(st->arcs_begin + i);
            if (!a) continue;
            stack.push_back({ a->target, item.second + (char)a->label });
        }
    }
}

void FstReader::prefix(const std::string& key,
                       std::vector<QueryResult>* out) const {
    if (!header_ || !out) return;
    uint32_t node = 0;
    if (!walk(key, &node)) return;
    std::vector<std::string> keys;
    collect(node, key, &keys);
    for (const auto& k : keys) {
        uint64_t v = lookup(k);
        if (v) out->push_back({ v, 0 });
    }
}

/* 模糊匹配：在 DAWG 上跑 Levenshtein DP。
 *
 * 旧实现每步都构造 std::string 做 visited 去重，开销占了 80% 以上；而 DAWG
 * 展开后是无环树，同一路径不可能两次入栈，那份去重其实没有剪掉任何东西。
 * 现在改成：
 *   - dp 用栈上 uint8_t[48][40]，按 depth 分层，回溯天然正确，零分配；
 *   - path 复用同一个 string，push/pop 代替拷贝；
 *   - 深度剪枝：depth 已经比 key 长出 k 时，再往下必然超标，直接停。
 * 单次调用只剩"访问节点 + 每节点 O(m) 的 DP 行"这一项真实成本。
 */
void FstReader::fuzzy_walk(int depth, uint32_t node, uint8_t (*dp)[40],
                           const std::string& key, std::string& path,
                           int m, int k, std::vector<QueryResult>* out) const {
    const FstState* st = state(node);
    if (!st) return;

    const uint8_t* cur = dp[depth];
    if (st->is_final && cur[m] <= (uint8_t)k) {
        uint64_t v = lookup(path);
        if (v) out->push_back({ v, (int)cur[m], path });
    }

    /* 再走一步就是 depth+1；若已用完 k 次插入额度，继续只会更差 */
    if (depth - m >= k) return;

    uint8_t* nxt = dp[depth + 1];
    for (uint32_t i = 0; i < st->arcs_count; ++i) {
        const FstArc* a = arc(st->arcs_begin + i);
        if (!a) continue;

        int row_min = (int)cur[0] + 1;   /* 新字符算一次插入 */
        nxt[0] = (uint8_t)row_min;
        for (int j = 1; j <= m; ++j) {
            int sub = (int)cur[j - 1] + (key[j - 1] == (char)a->label ? 0 : 1);
            int del = (int)cur[j] + 1;
            int ins = (int)nxt[j - 1] + 1;
            int v = sub < del ? sub : del;
            v = v < ins ? v : ins;
            nxt[j] = (uint8_t)v;
            if (v < row_min) row_min = v;
        }
        if (row_min > k) continue;       /* 这一整行都超标，整棵子树无解 */

        path.push_back((char)a->label);
        fuzzy_walk(depth + 1, a->target, dp, key, path, m, k, out);
        path.pop_back();
    }
}

void FstReader::fuzzy(const std::string& key, int max_edit,
                      std::vector<QueryResult>* out) const {
    if (!header_ || !out || key.empty()) return;
    const int m = (int)key.size();
    if (m <= 0 || m >= 40) return;             /* 拼音键远短于 40 */
    int k = max_edit;
    if (k < 0) k = 0;
    if (k > 3) k = 3;                          /* 模糊搜索最多 3 个编辑距离（结果已有排序，放宽到 3） */

    static const int kMaxDepth = 56;      /* m<=39, k<=8, 再留余量 */
    uint8_t dp[kMaxDepth][40];
    for (int j = 0; j <= m; ++j) dp[0][j] = (uint8_t)j;

    std::string path;
    path.reserve(m + k + 4);
    fuzzy_walk(0, header_->start_state, dp, key, path, m, k, out);
}

}  // namespace ime

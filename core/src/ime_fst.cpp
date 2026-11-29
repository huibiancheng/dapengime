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

    /* 写 keys.bin：按 key 字典序（调用者保证 values 已排序） */
    {
        std::ofstream f(keys_path, std::ios::binary);
        if (!f) return false;
        uint32_t n = (uint32_t)values.size();
        f.write((const char*)&n, 4);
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
    uint32_t n = *(const uint32_t*)keys_data;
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

uint64_t FstReader::lookup(const std::string& key) const {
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

void FstReader::fuzzy(const std::string& key, int max_edit,
                      std::vector<QueryResult>* out) const {
    if (!header_ || !out || key.empty()) return;
    const int m = (int)key.size();

    struct Frame {
        uint32_t node;
        std::vector<int> dp;
        std::string path;
    };
    std::vector<Frame> stack;
    std::vector<int> init(m + 1);
    for (int j = 0; j <= m; ++j) init[j] = j;
    stack.push_back({ header_->start_state, init, std::string() });

    std::set<std::string> visited;
    auto encode = [](const Frame& f) {
        std::string s = std::to_string(f.node) + "|";
        for (int v : f.dp) s += std::to_string(v) + ",";
        s += "|" + f.path;
        return s;
    };
    visited.insert(encode(stack.back()));

    while (!stack.empty()) {
        Frame fr = stack.back();
        stack.pop_back();
        const FstState* st = state(fr.node);
        if (!st) continue;

        if (st->is_final && fr.dp[m] <= max_edit) {
            uint64_t v = lookup(fr.path);
            if (v) out->push_back({ v, fr.dp[m] });
        }

        for (uint32_t i = 0; i < st->arcs_count; ++i) {
            const FstArc* a = arc(st->arcs_begin + i);
            if (!a) continue;
            std::vector<int> ndp(m + 1);
            ndp[0] = fr.dp[0] + 1;
            int row_min = ndp[0];
            for (int j = 1; j <= m; ++j) {
                int sub = fr.dp[j - 1] + (key[j - 1] != a->label ? 1 : 0);
                int del = fr.dp[j] + 1;
                int ins = ndp[j - 1] + 1;
                ndp[j] = std::min(std::min(sub, del), ins);
                if (ndp[j] < row_min) row_min = ndp[j];
            }
            if (row_min > max_edit) continue;
            Frame nf{ a->target, ndp, fr.path + (char)a->label };
            if (visited.insert(encode(nf)).second) stack.push_back(nf);
        }
    }
}

}  // namespace ime

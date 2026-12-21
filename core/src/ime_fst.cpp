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

/* 构建期生成高频前缀索引（与 tools/dictfmt.py 的 build_prefix_index 同规则） */
static std::vector<uint8_t> BuildPrefixIndex(
        const std::vector<std::pair<std::string, uint64_t>>& values,
        const std::vector<float>& best_w,
        const std::vector<float>* single_w) {
    static const size_t kThreshold = 256;
    static const size_t kShortLen = 2;
    static const size_t kMaxShort = 128;
    static const size_t kMaxLong = 64;
    static const size_t kSingleReserve = 64;

    struct Entry { std::string prefix; std::vector<uint32_t> vals; };
    std::vector<Entry> entries;
    const size_t n = values.size();

    auto topk = [&](size_t lo, size_t hi, size_t k, const std::vector<float>& w,
                    const std::vector<size_t>* skip, bool positive_only) {
        std::vector<size_t> ids;
        ids.reserve(hi - lo);
        for (size_t i = lo; i < hi; ++i) {
            if (positive_only && w[i] <= 0.0f) continue;
            if (skip && std::find(skip->begin(), skip->end(), i) != skip->end())
                continue;
            ids.push_back(i);
        }
        if (ids.size() > k) {
            std::partial_sort(ids.begin(), ids.begin() + k, ids.end(),
                [&](size_t a, size_t b) {
                    if (w[a] != w[b]) return w[a] > w[b];
                    return a < b;
                });
            ids.resize(k);
        }
        std::sort(ids.begin(), ids.end(), [&](size_t a, size_t b) {
            if (w[a] != w[b]) return w[a] > w[b];
            return a < b;
        });
        return ids;
    };

    auto walk = [&](auto&& self, const std::string& prefix,
                    size_t lo, size_t hi) -> void {
        const size_t k = prefix.size() <= kShortLen ? kMaxShort : kMaxLong;
        std::vector<size_t> sel = topk(lo, hi, k, best_w, nullptr, false);
        std::vector<size_t> chosen = sel;
        if (prefix.size() <= kShortLen && single_w) {
            std::vector<size_t> extra = topk(lo, hi, kSingleReserve,
                                             *single_w, &chosen, true);
            for (size_t i : extra) sel.push_back(i);
        }
        Entry e;
        e.prefix = prefix;
        bool has_exact = false;
        for (size_t i : sel) {
            uint32_t v = (uint32_t)values[i].second;
            e.vals.push_back(v);
            if (i == lo && values[i].first == prefix) has_exact = true;
        }
        if (values[lo].first == prefix && !has_exact)
            e.vals.insert(e.vals.begin(), (uint32_t)values[lo].second);
        entries.push_back(std::move(e));

        const size_t plen = prefix.size();
        size_t i = lo;
        while (i < hi) {
            const std::string& kb = values[i].first;
            if (kb.size() > plen) {
                const char ch = kb[plen];
                size_t j = i + 1;
                while (j < hi && values[j].first.size() > plen &&
                       values[j].first[plen] == ch) ++j;
                if (j - i > kThreshold)
                    self(self, prefix + ch, i, j);
                i = j;
            } else {
                ++i;
            }
        }
    };

    size_t i = 0;
    while (i < n) {
        const char ch = values[i].first.empty() ? 0 : values[i].first[0];
        if (values[i].first.empty()) { ++i; continue; }
        size_t j = i + 1;
        while (j < n && !values[j].first.empty() && values[j].first[0] == ch) ++j;
        if (j - i > kThreshold) walk(walk, std::string(1, ch), i, j);
        i = j;
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) { return a.prefix < b.prefix; });

    std::vector<uint8_t> buf;
    auto put_u32 = [&](uint32_t v) {
        buf.push_back((uint8_t)v); buf.push_back((uint8_t)(v >> 8));
        buf.push_back((uint8_t)(v >> 16)); buf.push_back((uint8_t)(v >> 24));
    };
    const uint32_t cnt = (uint32_t)entries.size();
    const size_t header_size = 16 + (size_t)cnt * 4;
    put_u32(kPrefixMagic);
    put_u32(kPrefixVersion);
    put_u32(cnt);
    put_u32(0);
    std::vector<uint8_t> body;
    uint32_t cur = (uint32_t)header_size;
    for (const auto& e : entries) {
        put_u32(cur);
        body.push_back((uint8_t)e.prefix.size());
        body.insert(body.end(), e.prefix.begin(), e.prefix.end());
        body.push_back((uint8_t)e.vals.size());
        for (uint32_t v : e.vals) {
            body.push_back((uint8_t)v); body.push_back((uint8_t)(v >> 8));
            body.push_back((uint8_t)(v >> 16)); body.push_back((uint8_t)(v >> 24));
            cur += 4;
        }
        cur += 2 + (uint32_t)e.prefix.size();
    }
    buf.insert(buf.end(), body.begin(), body.end());
    return buf;
}

bool FstBuilder::save(const char* fst_path, const char* keys_path,
                      const std::vector<std::pair<std::string, uint64_t>>& values,
                      const std::vector<float>* best_weights,
                      const std::vector<float>* single_weights) {
    MinResult r = minimize();

    /* 可选高频前缀索引：调用方给了权重（且与 values 等长）才生成 */
    std::vector<uint8_t> prefix_index;
    if (best_weights && best_weights->size() == values.size() &&
        single_weights && single_weights->size() == values.size()) {
        bool sorted = true;
        for (size_t i = 1; i < values.size(); ++i) {
            if (values[i - 1].first >= values[i].first) { sorted = false; break; }
        }
        if (sorted) prefix_index = BuildPrefixIndex(values, *best_weights,
                                                   single_weights);
    }

    /* 写 base.fst v3：状态分列 begin:u32 + flags:u16（bit15=is_final），
       弧分列 target:u32 + label:u8，去掉 3 字节对齐 padding */
    {
        const uint32_t ns = (uint32_t)r.states.size();
        const uint32_t na = (uint32_t)r.arcs.size();
        for (const auto& st : r.states) {
            if (st.arcs_count > 0x7FFFu) return false;   /* flags u16 放不下 */
        }
        const uint32_t fst_size = 24u + ns * 6u + na * 5u;
        std::ofstream f(fst_path, std::ios::binary);
        if (!f) return false;
        FstHeader h;
        h.magic = kFstMagic;
        h.version = kFstVersion;
        h.num_states = ns;
        h.num_arcs = na;
        h.start_state = r.start;
        h.reserved = prefix_index.empty() ? 0u : fst_size;
        f.write((const char*)&h, sizeof(h));
        std::vector<uint32_t> begins(ns);
        std::vector<uint16_t> flags(ns);
        for (uint32_t i = 0; i < ns; ++i) {
            begins[i] = r.states[i].arcs_begin;
            flags[i] = (uint16_t)(r.states[i].arcs_count |
                                  (r.states[i].is_final ? 0x8000u : 0u));
        }
        if (ns) {
            f.write((const char*)begins.data(), (std::streamsize)(begins.size() * 4));
            f.write((const char*)flags.data(), (std::streamsize)(flags.size() * 2));
        }
        std::vector<uint32_t> targets(na);
        std::vector<uint8_t> labels(na);
        for (uint32_t i = 0; i < na; ++i) {
            labels[i] = r.arcs[i].label;
            targets[i] = r.arcs[i].target;
        }
        if (na) {
            f.write((const char*)targets.data(), (std::streamsize)(targets.size() * 4));
            f.write((const char*)labels.data(), (std::streamsize)(labels.size()));
        }
        if (!prefix_index.empty()) {
            f.write((const char*)prefix_index.data(),
                    (std::streamsize)prefix_index.size());
        }
        if (!f.good()) return false;
    }

    /* 写 keys.bin v3：1.33n 取模槽 + 前缀压缩块（每块 16 条）+ u32 value */
    {
        const uint32_t n = (uint32_t)values.size();
        const uint32_t B = kKeysBlockSize;
        const uint32_t nblocks = n ? (n + B - 1) / B : 0;
        const uint32_t cap = n ? n + n / 3 + 1 : 1;
        std::vector<uint32_t> slots(cap, 0);
        for (uint32_t i = 0; i < n; ++i) {
            const std::string& k = values[i].first;
            if (k.size() > 255 || values[i].second > 0xFFFFFFFFull) return false;
            uint32_t h = fnv1a(k.data(), k.size()) % cap;
            while (slots[h] != 0) { h++; if (h == cap) h = 0; }
            slots[h] = i + 1;
        }
        std::vector<uint8_t> blob;
        blob.reserve((size_t)n * 16);
        std::vector<uint32_t> boffs(nblocks);
        for (uint32_t b = 0; b < nblocks; ++b) {
            boffs[b] = (uint32_t)blob.size();
            uint32_t end = std::min(n, (b + 1) * B);
            std::string prev;
            for (uint32_t i = b * B; i < end; ++i) {
                const std::string& k = values[i].first;
                size_t pfx = 0;
                if (i > b * B) {
                    size_t m = std::min(prev.size(), k.size());
                    while (pfx < m && prev[pfx] == k[pfx]) ++pfx;
                }
                blob.push_back((uint8_t)pfx);
                blob.push_back((uint8_t)(k.size() - pfx));
                blob.insert(blob.end(), k.begin() + pfx, k.end());
                uint32_t v = (uint32_t)values[i].second;
                blob.push_back((uint8_t)(v));
                blob.push_back((uint8_t)(v >> 8));
                blob.push_back((uint8_t)(v >> 16));
                blob.push_back((uint8_t)(v >> 24));
                prev = k;
            }
        }
        std::ofstream f(keys_path, std::ios::binary);
        if (!f) return false;
        uint32_t hdr[6] = { kKeysMagic, kKeysVersion, n, cap, B, nblocks };
        f.write((const char*)hdr, sizeof(hdr));
        if (!slots.empty())
            f.write((const char*)slots.data(), (std::streamsize)(slots.size() * 4));
        if (!boffs.empty())
            f.write((const char*)boffs.data(), (std::streamsize)(boffs.size() * 4));
        if (!blob.empty())
            f.write((const char*)blob.data(), (std::streamsize)blob.size());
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
    header_ = nullptr; fst_v3_ = false;
    prefix_index_ = nullptr; prefix_count_ = 0;
    states_ = nullptr; arcs_ = nullptr;
    v3_begin_ = nullptr; v3_flags_ = nullptr;
    v3_targets_ = nullptr; v3_labels_ = nullptr;
    owns_mapping_ = false;
    keys_base_ = nullptr; keys_size_ = 0; key_count_ = 0;
    key_offsets_ = nullptr; key_blob_ = nullptr; owns_keys_ = false;
    keys_v3_ = false; key_block_ = 0; key_nblocks_ = 0;
    key_block_offsets_ = nullptr; key_blob3_ = nullptr;
    hash_slots_.clear();
    hash_slots_.shrink_to_fit();
    hash_slots_ptr_ = nullptr;
    hash_mask_ = 0;
    hash_cap_ = 0;
    hash_mod_ = false;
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
    if (h->magic != kFstMagic) return false;
    const bool v3 = (h->version == kFstVersion);
    if (!v3 && h->version != kFstVersionV2) return false;

    const size_t ns = h->num_states;
    const size_t na = h->num_arcs;
    if (ns > (size_t)1 << 28 || na > (size_t)1 << 29) return false;
    size_t need = sizeof(FstHeader) +
                  (v3 ? ns * 6 + na * 5
                      : ns * sizeof(FstState) + na * sizeof(FstArc));
    if (fst_size < need) return false;
    if (!keys_data || keys_size < 8) return false;

    /* ---------- keys.bin ---------- */
    const uint32_t* khead = (const uint32_t*)keys_data;
    bool keys_ok = false;
    if (keys_size >= 24 && khead[0] == kKeysMagic && khead[1] == kKeysVersion) {
        /* v3：IKEY/3/n/cap/block_size/nblocks + 槽 + 块偏移 + 前缀压缩 blob */
        const uint32_t n = khead[2], cap = khead[3];
        const uint32_t bsz = khead[4], nb = khead[5];
        if (bsz == 0 || bsz > 255 || n > (1u << 26)) return false;
        if (cap <= n || cap == 0) return false;
        if (nb != (n ? (n + bsz - 1) / bsz : 0)) return false;
        const size_t hdr = 24;
        const size_t need_k = hdr + (size_t)cap * 4 + (size_t)nb * 4;
        if (keys_size < need_k) return false;
        keys_v3_ = true;
        key_count_ = n;
        key_block_ = bsz;
        key_nblocks_ = nb;
        hash_slots_ptr_ = khead + 6;
        hash_cap_ = cap;
        hash_mod_ = true;
        key_block_offsets_ =
            (const uint32_t*)((const char*)keys_data + hdr + (size_t)cap * 4);
        key_blob3_ = (const char*)keys_data + need_k;
        keys_ok = true;
    } else if (keys_size >= 16 && khead[0] == kKeysMagic) {
        /* 旧 IKEY v1：magic/version/hash_cap(2 的幂)/count + 槽 + 偏移 + blob */
        const uint32_t version = khead[1], cap = khead[2], n = khead[3];
        if (version != kKeysVersionLegacy || cap == 0 || (cap & (cap - 1)) != 0)
            return false;
        if (n > (1u << 26)) return false;
        const size_t need_k = 16 + (size_t)cap * 4 + (size_t)n * 4;
        if (keys_size < need_k) return false;
        key_count_ = n;
        hash_slots_ptr_ = khead + 4;
        hash_mask_ = cap - 1;
        hash_cap_ = cap;
        hash_mod_ = false;
        key_offsets_ =
            (const uint32_t*)((const char*)keys_data + 16 + (size_t)cap * 4);
        key_blob_ = (const char*)key_offsets_ + (size_t)n * 4;
        keys_ok = true;
    } else {
        /* 更旧的无 magic 格式：首 u32 即 count，启动时重建哈希 */
        const uint32_t n = khead[0];
        if (n > (1u << 26)) return false;
        if (keys_size < 8 + (size_t)n * 4) return false;
        key_count_ = n;
        key_offsets_ = (const uint32_t*)((const char*)keys_data + 4);
        key_blob_ = (const char*)key_offsets_ + (size_t)n * 4;
        keys_ok = true;
    }
    if (!keys_ok) return false;

    /* ---------- base.fst ---------- */
    mapped_ = fst_data; mapped_size_ = fst_size; header_ = h;
    fst_v3_ = v3;
    if (v3) {
        const char* base = (const char*)fst_data + sizeof(FstHeader);
        v3_begin_ = (const uint32_t*)base;
        v3_flags_ = (const uint16_t*)(base + ns * 4);
        v3_targets_ = (const uint32_t*)(base + ns * 6);
        v3_labels_ = (const uint8_t*)(base + ns * 6 + na * 4);
    } else {
        states_ = (const FstState*)((const char*)fst_data + sizeof(FstHeader));
        arcs_ = (const FstArc*)((const char*)states_ + sizeof(FstState) * ns);
    }
    owns_mapping_ = false;

    /* 可选高频前缀索引：v3 且 header.reserved != 0 时位于 FST 数据尾部。
       校验魔法/长度；损坏则忽略（退回遍历子树 + 上限兜底）。 */
    prefix_index_ = nullptr;
    prefix_count_ = 0;
    if (v3 && h->reserved != 0) {
        const size_t off = h->reserved;
        if (off >= need && off + 16 <= fst_size) {
            const uint32_t* ph = (const uint32_t*)((const char*)fst_data + off);
            const uint32_t cnt = ph[2];
            if (ph[0] == kPrefixMagic && ph[1] == kPrefixVersion &&
                cnt > 0 && cnt <= 65536 &&
                off + 16 + (size_t)cnt * 4 <= fst_size) {
                prefix_index_ = (const char*)ph;
                prefix_count_ = cnt;
            }
        }
    }

    keys_base_ = keys_data; keys_size_ = keys_size;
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
    if (!hash_slots_ptr_ && hash_slots_.empty()) build_key_index();
    return true;
}

uint32_t FstReader::state_begin(uint32_t id) const {
    return fst_v3_ ? v3_begin_[id] : states_[id].arcs_begin;
}

uint32_t FstReader::state_count(uint32_t id) const {
    return fst_v3_ ? (uint32_t)(v3_flags_[id] & 0x7FFFu) : states_[id].arcs_count;
}

bool FstReader::state_final(uint32_t id) const {
    return fst_v3_ ? ((v3_flags_[id] & 0x8000u) != 0) : (states_[id].is_final != 0);
}

uint8_t FstReader::arc_label(uint32_t idx) const {
    return fst_v3_ ? v3_labels_[idx] : arcs_[idx].label;
}

uint32_t FstReader::arc_target(uint32_t idx) const {
    return fst_v3_ ? v3_targets_[idx] : arcs_[idx].target;
}

bool FstReader::key_decode(uint32_t i, char* buf, size_t cap,
                           uint16_t* out_len, uint64_t* out_value) const {
    if (i >= key_count_) return false;
    if (keys_v3_) {
        const uint32_t blk = i / key_block_;
        const uint32_t j = i % key_block_;
        if (blk >= key_nblocks_) return false;
        const char* end = (const char*)keys_base_ + keys_size_;
        const char* p = key_blob3_ + key_block_offsets_[blk];
        if (p < key_blob3_ || p > end) return false;
        uint32_t cur = 0;
        uint32_t val = 0;
        for (uint32_t e = 0; e <= j; ++e) {
            if (p + 2 > end) return false;
            const uint32_t pl = (uint8_t)p[0];
            const uint32_t sl = (uint8_t)p[1];
            p += 2;
            if (pl > cur || pl + sl >= cap) return false;
            if (p + sl + 4 > end) return false;
            std::memcpy(buf + pl, p, sl);
            cur = pl + sl;
            p += sl;
            std::memcpy(&val, p, 4);
            p += 4;
        }
        *out_len = (uint16_t)cur;
        *out_value = val;
        return true;
    }
    /* 旧布局：key_offsets_ + key_blob_，每项 [u16 len][key][u64 value] */
    const uint32_t off = key_offsets_[i];
    const char* end = (const char*)keys_base_ + keys_size_;
    const char* p = key_blob_ + off;
    if (p < key_blob_ || p + 2 > end) return false;
    uint16_t len = 0;
    std::memcpy(&len, p, 2);
    p += 2;
    if (p + len + 8 > end || len >= cap) return false;
    uint64_t v = 0;
    std::memcpy(&v, p + len, 8);
    std::memcpy(buf, p, len);
    *out_len = len;
    *out_value = v;
    return true;
}

bool FstReader::key_at_index(uint32_t i, std::string* out_key,
                             uint64_t* out_value) const {
    char buf[256];
    uint16_t len = 0;
    uint64_t v = 0;
    if (!key_decode(i, buf, sizeof(buf), &len, &v)) return false;
    if (out_key) out_key->assign(buf, len);
    if (out_value) *out_value = v;
    return true;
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
    if (key_count_ == 0 || keys_v3_ || !key_offsets_ || !key_blob_ ||
        keys_size_ == 0) return;
    size_t cap = 1;
    while (cap < (size_t)key_count_ * 2) cap <<= 1;
    hash_slots_.assign(cap, 0);
    hash_mask_ = (uint32_t)(cap - 1);
    hash_cap_ = (uint32_t)cap;
    hash_mod_ = false;
    char buf[256];
    uint16_t len = 0;
    uint64_t v = 0;
    for (uint32_t i = 0; i < key_count_; ++i) {
        if (!key_decode(i, buf, sizeof(buf), &len, &v)) continue;
        uint32_t h = fnv1a(buf, len) & hash_mask_;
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
    const uint32_t cap = hash_cap_ ? hash_cap_ : (hash_mask_ + 1);
    if (cap == 0) return lookup_binary(key);
    const size_t m = key.size();
    if (m > 255) return 0;
    uint32_t h = fnv1a(key.data(), m);
    h = hash_mod_ ? (h % cap) : (h & hash_mask_);
    char buf[256];
    for (uint32_t probes = 0; probes < cap; ++probes) {
        const uint32_t slot = slots[h];
        if (slot == 0) return 0;
        uint16_t len = 0;
        uint64_t v = 0;
        if (key_decode(slot - 1, buf, sizeof(buf), &len, &v) &&
            len == m && std::memcmp(buf, key.data(), m) == 0) {
            return v;
        }
        h = (h + 1 == cap) ? 0 : (h + 1);
    }
    return 0;
}

uint64_t FstReader::lookup_binary(const std::string& key) const {
    if (key_count_ == 0) return 0;
    uint32_t lo = 0, hi = key_count_;
    char buf[256];
    uint16_t len = 0;
    uint64_t v = 0;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (!key_decode(mid, buf, sizeof(buf), &len, &v)) return 0;
        const size_t n = std::min<size_t>(len, key.size());
        int cmp = std::memcmp(buf, key.data(), n);
        if (cmp == 0) {
            if (len < key.size()) cmp = -1;
            else if (len > key.size()) cmp = 1;
        }
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= key_count_) return 0;
    if (!key_decode(lo, buf, sizeof(buf), &len, &v)) return 0;
    if (len != key.size() || std::memcmp(buf, key.data(), len) != 0) return 0;
    return v;
}

bool FstReader::walk(const std::string& key, uint32_t* out_state) const {
    if (!header_) return false;
    uint32_t cur = header_->start_state;
    for (unsigned char ch : key) {
        if (cur >= header_->num_states) return false;
        const uint32_t begin = state_begin(cur);
        const uint32_t cnt = state_count(cur);
        bool found = false;
        for (uint32_t i = 0; i < cnt; ++i) {
            const uint32_t idx = begin + i;
            if (idx >= header_->num_arcs) return false;
            if (arc_label(idx) == (uint8_t)ch) {
                cur = arc_target(idx);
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
    if (node >= header_->num_states || !state_final(node)) return false;
    const uint64_t v = lookup(key);
    if (v == 0) return false;
    if (out_value) *out_value = v;
    return true;
}

void FstReader::collect(uint32_t node, const std::string& path,
                        std::vector<std::string>* out,
                        size_t max_keys) const {
    std::vector<std::pair<uint32_t, std::string>> stack;
    stack.push_back({ node, path });
    while (!stack.empty()) {
        if (max_keys && out->size() >= max_keys) return;
        auto item = stack.back();
        stack.pop_back();
        if (item.first >= header_->num_states) continue;
        const uint32_t begin = state_begin(item.first);
        const uint32_t cnt = state_count(item.first);
        if (state_final(item.first)) out->push_back(item.second);
        for (uint32_t i = 0; i < cnt; ++i) {
            const uint32_t idx = begin + i;
            if (idx >= header_->num_arcs) continue;
            stack.push_back({ arc_target(idx),
                              item.second + (char)arc_label(idx) });
        }
    }
}

/* 高频前缀索引条目：
 *   [u8 plen][plen bytes prefix][u8 n][n * u32 候选偏移]
 * 头部 16B 后跟 count 个相对索引起点的 u32 偏移，按前缀字典序排列。 */
bool FstReader::prefix_index_lookup(const std::string& key,
                                    std::vector<QueryResult>* out) const {
    if (!prefix_index_ || prefix_count_ == 0) return false;
    const uint32_t* offs = (const uint32_t*)(prefix_index_ + 16);
    uint32_t lo = 0, hi = prefix_count_;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        const char* e = prefix_index_ + offs[mid];
        const uint8_t plen = (uint8_t)e[0];
        const char* ps = e + 1;
        const size_t common = key.size() < plen ? key.size() : plen;
        int cmp = std::memcmp(key.data(), ps, common);
        if (cmp == 0) cmp = (int)key.size() - (int)plen;
        if (cmp < 0) {
            hi = mid;
        } else if (cmp > 0) {
            lo = mid + 1;
        } else {
            const uint8_t n = (uint8_t)e[1 + plen];
            const char* p = e + 2 + plen;
            for (uint8_t i = 0; i < n; ++i) {
                uint32_t v = 0;
                std::memcpy(&v, p + (size_t)i * 4, 4);
                if (v) out->push_back({ v, 0 });
            }
            return true;
        }
    }
    return false;
}

/* 未收录进前缀索引时的兜底遍历上限：正常数据里重前缀都已进索引，
   这里只防旧数据 / 异常输入把整棵大子树扫穿。 */
static const size_t kPrefixScanCap = 4096;

void FstReader::prefix(const std::string& key,
                       std::vector<QueryResult>* out) const {
    if (!header_ || !out) return;
    if (prefix_index_lookup(key, out)) return;
    uint32_t node = 0;
    if (!walk(key, &node)) return;
    std::vector<std::string> keys;
    collect(node, key, &keys, kPrefixScanCap);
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
                           int m, int k, std::vector<QueryResult>* out,
                           uint32_t* budget) const {
    if (node >= header_->num_states || *budget == 0) return;
    --*budget;
    const uint32_t begin = state_begin(node);
    const uint32_t cnt = state_count(node);

    const uint8_t* cur = dp[depth];
    if (state_final(node) && cur[m] <= (uint8_t)k) {
        uint64_t v = lookup(path);
        if (v) out->push_back({ v, (int)cur[m], path });
    }

    /* 再走一步就是 depth+1；若已用完 k 次插入额度，继续只会更差 */
    if (depth - m >= k) return;

    uint8_t* nxt = dp[depth + 1];
    for (uint32_t i = 0; i < cnt; ++i) {
        if (*budget == 0) return;
        const uint32_t idx = begin + i;
        if (idx >= header_->num_arcs) continue;
        const uint8_t label = arc_label(idx);
        const uint32_t target = arc_target(idx);

        int row_min = (int)cur[0] + 1;   /* 新字符算一次插入 */
        nxt[0] = (uint8_t)row_min;
        for (int j = 1; j <= m; ++j) {
            int sub = (int)cur[j - 1] + (key[j - 1] == (char)label ? 0 : 1);
            int del = (int)cur[j] + 1;
            int ins = (int)nxt[j - 1] + 1;
            int v = sub < del ? sub : del;
            v = v < ins ? v : ins;
            nxt[j] = (uint8_t)v;
            if (v < row_min) row_min = v;
        }
        if (row_min > k) continue;       /* 这一整行都超标，整棵子树无解 */

        path.push_back((char)label);
        fuzzy_walk(depth + 1, target, dp, key, path, m, k, out, budget);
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
    /* 节点访问预算：每个节点都要做 O(m) 的 DP 行，极端串（长串 + k=3）
       可能展开出百万级节点。预算耗尽即返回已找到的命中，最坏耗时封顶。
       正常词长的模糊查询远用不到这个量级。 */
    static const uint32_t kFuzzyNodeBudget = 300000;
    uint32_t budget = kFuzzyNodeBudget;
    fuzzy_walk(0, header_->start_state, dp, key, path, m, k, out, &budget);
}

}  // namespace ime

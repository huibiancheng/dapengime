#include "ime_core.h"
#include "ime_emoji.h"
#include "ime_filemap.h"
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

#include "ime_internal.h"

bool CandTable::open(const char* path) {
    ime::MapError merr = ime::MapError::kOk;
    if (!map_.Open(path, &merr)) {
        if (merr == ime::MapError::kOpenFailed) set_error("无法打开候选表文件");
        else if (merr == ime::MapError::kEmpty) set_error("候选表文件为空");
        else set_error("mmap 失败");
        return false;
    }
    mapped_ = map_.data();
    size_ = map_.size();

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

bool AbbrevTable::open(const char* path) {
    if (!map_.Open(path)) return false;
    base_ = map_.data();
    size_ = map_.size();
    if (size_ < 8) return false;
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

bool InitialTable::open(const char* path) {
    if (!map_.Open(path)) return false;
    base_ = map_.data();
    size_ = map_.size();
    if (size_ < 4) return false;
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

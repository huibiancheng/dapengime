#include "ime_emoji.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace ime {
namespace {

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

std::string LowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

/* 各关键词类型的基础分：中文精确 > 拼音精确 > 英文精确 > 首字母精确 */
float BaseScore(uint8_t type, bool exact) {
    if (exact) {
        switch (type) {
            case 3: return 1000.0f;
            case 0: return 950.0f;
            case 2: return 900.0f;
            default: return 700.0f;
        }
    }
    switch (type) {
        case 3: return 500.0f;
        case 0: return 480.0f;
        case 2: return 450.0f;
        default: return 300.0f;
    }
}

}  // namespace

bool EmojiIndex::load(const std::string& path) {
    entries_.clear();
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return false;

    char magic[8];
    if (!in.read(magic, 8) || std::memcmp(magic, "DPEMOJI1", 8) != 0) return false;

    uint32_t count = 0;
    if (!ReadU32(in, &count) || count == 0 || count > 20000) return false;
    entries_.reserve(count);

    for (uint32_t i = 0; i < count; ++i) {
        Entry e{};
        uint16_t len = 0;
        if (!ReadU16(in, &len) || len == 0 || len > 60) return false;
        e.text.resize(len);
        if (!in.read(&e.text[0], len)) return false;
        if (!ReadU16(in, &e.weight)) return false;

        uint16_t kw_count = 0;
        if (!ReadU16(in, &kw_count) || kw_count > 64) return false;
        for (uint16_t k = 0; k < kw_count; ++k) {
            unsigned char type = 0;
            if (!in.read(reinterpret_cast<char*>(&type), 1)) return false;
            uint16_t kw_len = 0;
            if (!ReadU16(in, &kw_len) || kw_len == 0 || kw_len > 128) return false;
            std::string kw(kw_len, '\0');
            if (!in.read(&kw[0], kw_len)) return false;
            e.kws.emplace_back(type, std::move(kw));
        }
        entries_.push_back(std::move(e));
    }
    return !entries_.empty();
}

int EmojiIndex::query(const char* q, int max_results, ImeCandidate* out) const {
    if (!q || !*q || max_results <= 0 || !out) return 0;

    std::string query(q);
    bool ascii = true;
    for (unsigned char c : query) {
        if (c >= 0x80) {
            ascii = false;
            break;
        }
    }
    if (ascii) query = LowerAscii(query);

    struct Hit {
        float score;
        uint16_t weight;
        size_t index;
    };
    std::vector<Hit> hits;
    hits.reserve(32);

    for (size_t i = 0; i < entries_.size(); ++i) {
        const Entry& e = entries_[i];
        float best = -1.0f;
        for (const auto& kw : e.kws) {
            const std::string& s = kw.second;
            bool exact = (s == query);
            bool prefix = !exact && s.size() > query.size() &&
                          s.compare(0, query.size(), query) == 0;
            if (!exact && !prefix) continue;
            const float score = BaseScore(kw.first, exact) + e.weight * 0.05f;
            if (score > best) best = score;
        }
        if (best > 0.0f) hits.push_back({best, e.weight, i});
    }

    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.weight > b.weight;
    });

    const int n = std::min(max_results, static_cast<int>(hits.size()));
    for (int i = 0; i < n; ++i) {
        const Entry& e = entries_[hits[static_cast<size_t>(i)].index];
        std::memset(&out[i], 0, sizeof(out[i]));
        std::strncpy(out[i].word, e.text.c_str(), sizeof(out[i].word) - 1);
        out[i].weight = hits[static_cast<size_t>(i)].score;
        out[i].pinyin_len = 0;
        out[i].is_user = 0;
    }
    return n;
}

}  // namespace ime

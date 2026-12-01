#ifndef DAPENGIME_IME_EMOJI_H
#define DAPENGIME_IME_EMOJI_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "ime_core.h"

namespace ime {

/* 表情索引：data/emoji.bin，构建脚本见 tools/build_emoji.py */
class EmojiIndex {
public:
    bool load(const std::string& path);
    bool valid() const { return !entries_.empty(); }
    int query(const char* q, int max_results, ImeCandidate* out) const;

private:
    struct Entry {
        std::string text;                                  /* UTF-8 表情 */
        uint16_t weight;                                   /* 热度序，越大越靠前 */
        std::vector<std::pair<uint8_t, std::string>> kws;  /* 0=拼音 1=首字母 2=英文 3=中文 */
    };
    std::vector<Entry> entries_;
};

}  // namespace ime

#endif

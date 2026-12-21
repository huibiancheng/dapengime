/*
 * build_dict - 离线词典构建工具 (FST v3 + 候选表 CAN3)
 *
 * 输入：词库文本，每行 "拼音<TAB>词<TAB>词频"
 * 输出：base.fst（压缩 FST）+ keys.bin（key->value 索引）+ candidates.bin（候选表 v3）
 *
 * 用法：build_dict.exe lexicon.txt base.fst keys.bin candidates.bin
 * 编译：cl /EHsc /Icore/include build_dict.cpp core/src/ime_fst.cpp
 *
 * 说明：与 tools/build_dict_v2.py 输出的 base.fst / keys.bin / candidates.bin
 *      v3 格式一致（base.fst/keys.bin 由 FstBuilder::save 写出，候选表在此
 *      按 CAN3 布局写出）。abbrev.bin 需另行用 tools/build_abbrev.py 或
 *      tools/convert_abbrev_v3.py 生成。
 */

#include "ime_fst.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

static const uint32_t kCandMagicV3 = 0x334E4143u;  // 'CAN3'
static const double kWeightScale = 32.0;
static const uint32_t kWeightMax = 65535;

struct Entry {
    std::string word;
    float weight;
};

static uint16_t quant_weight(float w) {
    double q = std::floor((double)w * kWeightScale + 0.5);
    if (q < 0 || q > (double)kWeightMax) {
        std::fprintf(stderr, "权重 %f 超出 u16 定点范围（0~2047.97）\n", (double)w);
        std::exit(1);
    }
    return (uint16_t)q;
}

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr,
            "用法: build_dict <lexicon.txt> <base.fst> <keys.bin> <candidates.bin>\n");
        return 1;
    }
    const char* lex_path = argv[1];
    const char* fst_path = argv[2];
    const char* keys_path = argv[3];
    const char* cand_path = argv[4];

    /* 1. 读词库并按拼音分组 */
    std::map<std::string, std::vector<Entry>> groups;
    std::ifstream fin(lex_path);
    if (!fin) {
        std::fprintf(stderr, "无法打开词库: %s\n", lex_path);
        return 1;
    }
    std::string line;
    int lineno = 0;
    while (std::getline(fin, line)) {
        ++lineno;
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string py, word, freq;
        if (!std::getline(ss, py, '\t')) continue;
        if (!std::getline(ss, word, '\t')) continue;
        if (!std::getline(ss, freq, '\t')) freq = "1";
        if (py.empty() || word.empty()) continue;
        float w = (float)std::atof(freq.c_str());
        if (w <= 0) w = 1.0f;
        groups[py].push_back({ word, w });
    }

    if (groups.empty()) {
        std::fprintf(stderr, "词库为空\n");
        return 1;
    }

    /* 2. 生成候选表 CAN3（groups 是 map，天然按拼音字典序）：
     *    [u32 'CAN3'][u32 count][u32 off_bytes(3|4)]
     *    [offsets: count x off_bytes]
     *    blob: 块 [u8 n]（n==255 时后跟 u32），
     *          每条 [u8 len]（len==255 时后跟 u32）+ word + [u16 weight=round(w*32)]
     */
    std::vector<std::string> pys;
    std::vector<uint8_t> blob;
    auto append_u32 = [&](uint32_t v) {
        blob.push_back((uint8_t)v);
        blob.push_back((uint8_t)(v >> 8));
        blob.push_back((uint8_t)(v >> 16));
        blob.push_back((uint8_t)(v >> 24));
    };
    auto append_u16 = [&](uint16_t v) {
        blob.push_back((uint8_t)v);
        blob.push_back((uint8_t)(v >> 8));
    };

    for (auto& kv : groups) {
        pys.push_back(kv.first);
        auto& vec = kv.second;
        std::sort(vec.begin(), vec.end(),
                  [](const Entry& a, const Entry& b) {
                      if (a.weight != b.weight) return a.weight > b.weight;
                      return a.word < b.word;
                  });
        size_t n = vec.size();
        if (n >= 255) {
            blob.push_back(255);
            append_u32((uint32_t)n);
        } else {
            blob.push_back((uint8_t)n);
        }
        for (const auto& e : vec) {
            if (e.word.size() >= 255) {
                std::fprintf(stderr, "候选词超过 254 字节: %s\n", e.word.c_str());
                return 1;
            }
            uint8_t len = (uint8_t)e.word.size();
            blob.push_back(len);
            blob.insert(blob.end(), e.word.begin(), e.word.end());
            append_u16(quant_weight(e.weight));
        }
    }

    const size_t nkeys = pys.size();
    size_t off_bytes = 3;
    size_t header = 12 + nkeys * off_bytes;
    if (header + blob.size() >= (size_t)1 << 24) {
        off_bytes = 4;
        header = 12 + nkeys * off_bytes;
    }
    std::vector<uint32_t> offsets(nkeys);
    size_t pos = 0;
    size_t cur = header;
    for (size_t i = 0; i < nkeys; ++i) {
        if (cur >= ((size_t)1 << 32)) {
            std::fprintf(stderr, "候选表偏移超出 u32\n");
            return 1;
        }
        offsets[i] = (uint32_t)cur;
        size_t n = blob[pos++];
        if (n == 255) {
            n = (size_t)blob[pos] | ((size_t)blob[pos + 1] << 8) |
                ((size_t)blob[pos + 2] << 16) | ((size_t)blob[pos + 3] << 24);
            pos += 4;
        }
        for (size_t k = 0; k < n; ++k) {
            uint8_t ln = blob[pos];
            pos += 1 + ln + 2;
        }
        cur = header + pos;
    }

    {
        std::ofstream fout(cand_path, std::ios::binary);
        if (!fout) {
            std::fprintf(stderr, "无法写候选表: %s\n", cand_path);
            return 1;
        }
        uint32_t magic = kCandMagicV3;
        uint32_t count = (uint32_t)nkeys;
        uint32_t ob = (uint32_t)off_bytes;
        fout.write((const char*)&magic, 4);
        fout.write((const char*)&count, 4);
        fout.write((const char*)&ob, 4);
        for (size_t i = 0; i < nkeys; ++i) {
            uint32_t v = offsets[i];
            fout.put((char)(v & 0xFF));
            fout.put((char)((v >> 8) & 0xFF));
            fout.put((char)((v >> 16) & 0xFF));
            if (off_bytes == 4) fout.put((char)((v >> 24) & 0xFF));
        }
        fout.write((const char*)blob.data(), (std::streamsize)blob.size());
    }

    /* 3. 构建 FST v3：key=拼音（无 value），value 存 keys.bin（候选偏移）。
       同时传每个拼音键的最高词权 / 最高单字权重，写出高频前缀索引（IPFX），
       与 tools/build_dict_v2.py 产出对齐。 */
    ime::FstBuilder builder;
    std::vector<std::pair<std::string, uint64_t>> values;
    std::vector<float> best_weights, single_weights;
    for (size_t i = 0; i < nkeys; ++i) {
        builder.insert(pys[i]);
        values.push_back({ pys[i], (uint64_t)offsets[i] });
        float bw = 0.0f, sw = 0.0f;
        for (const auto& e : groups[pys[i]]) {
            if (e.weight > bw) bw = e.weight;
            /* 单字（一个 UTF-8 汉字，3 字节）最高权重 */
            if (e.word.size() == 3 &&
                (unsigned char)e.word[0] >= 0xE4 &&
                (unsigned char)e.word[0] <= 0xE9 && e.weight > sw) {
                sw = e.weight;
            }
        }
        best_weights.push_back(bw);
        single_weights.push_back(sw);
    }
    if (!builder.save(fst_path, keys_path, values, &best_weights,
                      &single_weights)) {
        std::fprintf(stderr, "无法写 FST: %s\n", fst_path);
        return 1;
    }

    std::printf("词库: %d 行, %zu 个拼音键, %zu 个 DAWG 状态\n",
                lineno, nkeys, builder.state_count());
    std::printf("已生成: %s\n", fst_path);
    std::printf("已生成: %s\n", keys_path);
    std::printf("已生成: %s (%zu 字节)\n", cand_path, header + blob.size());
    return 0;
}

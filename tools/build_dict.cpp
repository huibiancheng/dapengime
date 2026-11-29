/*
 * build_dict - 离线词典构建工具 (FST v2)
 *
 * 输入：词库文本，每行 "拼音<TAB>词<TAB>词频"
 * 输出：base.fst（压缩 FST 结构） + keys.bin（key->value 索引） + candidates.bin（候选表）
 *
 * 用法：build_dict.exe lexicon.txt base.fst keys.bin candidates.bin
 * 编译：cl /EHsc /Icore/include build_dict.cpp core/src/ime_fst.cpp
 */

#include "ime_fst.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

static const uint32_t kCandMagic = 0x444E4143u;  // 'CAND'

struct Entry {
    std::string word;
    float weight;
};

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

    /* 2. 生成候选表（groups 是 map，天然按拼音字典序） */
    std::vector<uint32_t> offsets(groups.size());
    std::vector<uint8_t> blob;
    auto append_u32 = [&](uint32_t v) {
        blob.push_back((uint8_t)v);
        blob.push_back((uint8_t)(v >> 8));
        blob.push_back((uint8_t)(v >> 16));
        blob.push_back((uint8_t)(v >> 24));
    };

    size_t gi = 0;
    for (auto& kv : groups) {
        offsets[gi] = (uint32_t)(8 + groups.size() * 4 + blob.size());
        auto& vec = kv.second;
        std::sort(vec.begin(), vec.end(),
                  [](const Entry& a, const Entry& b) {
                      if (a.weight != b.weight) return a.weight > b.weight;
                      return a.word < b.word;
                  });
        append_u32((uint32_t)vec.size());
        for (const auto& e : vec) {
            uint16_t len = (uint16_t)std::min(e.word.size(), (size_t)65535);
            blob.push_back((uint8_t)len);
            blob.push_back((uint8_t)(len >> 8));
            blob.insert(blob.end(), e.word.begin(), e.word.begin() + len);
            uint32_t bits;
            std::memcpy(&bits, &e.weight, 4);
            append_u32(bits);
        }
        ++gi;
    }

    {
        std::ofstream fout(cand_path, std::ios::binary);
        if (!fout) {
            std::fprintf(stderr, "无法写候选表: %s\n", cand_path);
            return 1;
        }
        uint32_t magic = kCandMagic;
        uint32_t count = (uint32_t)groups.size();
        fout.write((const char*)&magic, 4);
        fout.write((const char*)&count, 4);
        fout.write((const char*)offsets.data(), offsets.size() * 4);
        fout.write((const char*)blob.data(), blob.size());
    }

    /* 3. 构建 FST v2：key=拼音（无 value），value 存 keys.bin */
    ime::FstBuilder builder;
    std::vector<std::pair<std::string, uint64_t>> values;
    gi = 0;
    for (const auto& kv : groups) {
        builder.insert(kv.first);
        values.push_back({ kv.first, offsets[gi] });
        ++gi;
    }
    if (!builder.save(fst_path, keys_path, values)) {
        std::fprintf(stderr, "无法写 FST: %s\n", fst_path);
        return 1;
    }

    std::printf("词库: %d 行, %zu 个拼音键, %zu 个 DAWG 状态\n",
                lineno, groups.size(), builder.state_count());
    std::printf("已生成: %s\n", fst_path);
    std::printf("已生成: %s\n", keys_path);
    std::printf("已生成: %s (%zu 字节)\n", cand_path,
                8 + groups.size() * 4 + blob.size());
    return 0;
}

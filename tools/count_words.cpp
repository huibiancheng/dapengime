// count_words.cpp —— 在指定语料集合里统计给定词表的出现次数
//
// 用途：对新词挖掘出的候选词分别统计「旧语料」和「新语料」频次，
// 用 new/old 比值区分真正的时效新词与 2019 年以前就存在的老碎片，
// 同时给 data/lexicon_extra.txt 提供语料口径权重。
//
// 用法：
//   g++ -O2 -std=c++17 -o build/count_words tools/count_words.cpp
//   build/count_words --words <words.tsv> --out <counts.tsv> --old f1 f2 ... --new f1 f2 ...
// 输入 words.tsv：每行第一列是词（长度 1~--max-len，默认 12 个汉字，其余列忽略）。
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

std::vector<uint32_t> Utf8ToCjk(const std::string& s) {
    std::vector<uint32_t> out;
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char b = (unsigned char)s[i];
        uint32_t cp = 0;
        size_t extra = 0;
        if (b < 0x80) { cp = b; extra = 0; }
        else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; extra = 1; }
        else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; extra = 2; }
        else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; extra = 3; }
        else { ++i; continue; }
        if (i + extra >= n) break;
        bool ok = true;
        for (size_t k = 1; k <= extra; ++k) {
            unsigned char c = (unsigned char)s[i + k];
            if ((c & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (c & 0x3F);
        }
        if (!ok) { ++i; continue; }
        i += 1 + extra;
        if (cp >= 0x4E00 && cp <= 0x9FFF) out.push_back(cp);
        else { out.push_back(0); }  // 非汉字占位，作为边界
    }
    return out;
}

template <class Fn>
void ForEachRun(const std::string& line, Fn on_run) {
    std::vector<uint32_t> run;
    size_t i = 0, n = line.size();
    while (i < n) {
        unsigned char b = (unsigned char)line[i];
        uint32_t cp = 0;
        size_t extra = 0;
        if (b < 0x80) { cp = b; extra = 0; }
        else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; extra = 1; }
        else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; extra = 2; }
        else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; extra = 3; }
        else { ++i; continue; }
        if (i + extra >= n) break;
        bool ok = true;
        for (size_t k = 1; k <= extra; ++k) {
            if (i + k >= n) { ok = false; break; }
            unsigned char c = (unsigned char)line[i + k];
            if ((c & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (c & 0x3F);
        }
        if (!ok) { ++i; continue; }
        i += 1 + extra;
        if (cp >= 0x4E00 && cp <= 0x9FFF) run.push_back(cp);
        else if (!run.empty()) { on_run(run); run.clear(); }
    }
    if (!run.empty()) on_run(run);
}

}  // namespace

struct TrieNode {
    std::unordered_map<uint32_t, uint32_t> next;
    uint32_t idx = 0xFFFFFFFFu;
};

int main(int argc, char** argv) {
    std::string words_path, out_path;
    int max_len = 12;
    std::vector<std::string> old_files, new_files;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--words") words_path = next();
        else if (a == "--out") out_path = next();
        else if (a == "--max-len") max_len = std::stoi(next());
        else if (a == "--old") { while (i + 1 < argc && argv[i + 1][0] != '-') old_files.push_back(argv[++i]); }
        else if (a == "--new") { while (i + 1 < argc && argv[i + 1][0] != '-') new_files.push_back(argv[++i]); }
        else { std::cerr << "unknown arg " << a << "\n"; return 2; }
    }
    if (words_path.empty() || out_path.empty() || (old_files.empty() && new_files.empty())) {
        std::cerr << "usage: count_words --words <w.tsv> --out <o.tsv> --old <files...> --new <files...>\n";
        return 2;
    }

    // 词表进 Trie（按汉字序列逐层走，支持任意长度词，避免按位置切 2/3/4 字的遗漏）
    std::vector<std::string> words;
    std::vector<TrieNode> trie(1);
    {
        std::ifstream in(words_path);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            size_t t = line.find('\t');
            std::string w = line.substr(0, t);
            if (w.size() >= 3 && w[0] == '\xEF' && w[1] == '\xBB' && w[2] == '\xBF') w = w.substr(3);
            auto cps = Utf8ToCjk(w);
            if (cps.empty() || cps.size() > (size_t)max_len) continue;
            bool all_cjk = true;
            for (uint32_t c : cps) if (!c) all_cjk = false;
            if (!all_cjk) continue;
            uint32_t node = 0;
            for (uint32_t c : cps) {
                auto it = trie[node].next.find(c);
                if (it == trie[node].next.end()) {
                    uint32_t child = (uint32_t)trie.size();
                    trie[node].next.emplace(c, child);
                    trie.emplace_back();
                    node = child;
                } else {
                    node = it->second;
                }
            }
            if (trie[node].idx == 0xFFFFFFFFu) {
                trie[node].idx = (uint32_t)words.size();
                words.push_back(w);
            }
        }
    }
    const size_t W = words.size();
    std::vector<uint64_t> cnt_old(W, 0), cnt_new(W, 0);
    std::cerr << "words: " << W << " trie nodes: " << trie.size() << "\n";

    auto scan = [&](const std::vector<std::string>& files, std::vector<uint64_t>& cnt) {
        for (const auto& f : files) {
            std::ifstream in(f, std::ios::binary);
            if (!in) { std::cerr << "cannot open " << f << "\n"; continue; }
            std::string line;
            while (std::getline(in, line)) {
                ForEachRun(line, [&](const std::vector<uint32_t>& run) {
                    size_t L = run.size();
                    for (size_t i = 0; i < L; ++i) {
                        uint32_t node = 0;
                        size_t lim = std::min(L, i + (size_t)max_len);
                        for (size_t k = i; k < lim; ++k) {
                            auto it = trie[node].next.find(run[k]);
                            if (it == trie[node].next.end()) break;
                            node = it->second;
                            if (trie[node].idx != 0xFFFFFFFFu) cnt[trie[node].idx]++;
                        }
                    }
                });
            }
        }
    };
    scan(old_files, cnt_old);
    scan(new_files, cnt_new);

    FILE* fp = std::fopen(out_path.c_str(), "w");
    if (!fp) { std::cerr << "cannot write " << out_path << "\n"; return 1; }
    std::fprintf(fp, "word\told_cnt\tnew_cnt\ttotal\n");
    for (size_t i = 0; i < W; ++i) {
        std::fprintf(fp, "%s\t%llu\t%llu\t%llu\n", words[i].c_str(),
                     (unsigned long long)cnt_old[i], (unsigned long long)cnt_new[i],
                     (unsigned long long)(cnt_old[i] + cnt_new[i]));
    }
    std::fclose(fp);
    std::cerr << "wrote " << out_path << "\n";
    return 0;
}

// mine_lexicon.cpp —— 从中文语料里挖「词典里没有的词」
//
// 做法是经典的新词发现三件套，全部在构建期离线跑：
//   1. 在平衡抽样上统计 2~3 字 CJK ngram 频次（FlatCounter 开放寻址哈希）；
//   2. 过滤掉已在词典（data/lexicon.txt）里的词；
//   3. 凝固度 min-PMI + 左右边界熵 + 全语料复核频次，输出候选 TSV。
//
// 只输出候选，不直接写词典。实测纯统计法在 10 亿字上只有约 3% 的结果是
// 真词（大量「治疗方 / 个小时 / 了一下」跨词碎片），所以候选表只当词根池：
//   - 灰区词落 build/lexicon_candidates.tsv 备查，不进 git（data/ 整体忽略）；
//   - 真正入典的词由人工从候选 + 业务场景整理成 data/lexicon_extra.txt /
//     data/lexicon_domain.txt（拼音\t词\t权重），再用 build/count_words 复核频次，
//     最后 convert_lexicon.py 合并。
//
// 用法（在仓库根目录）：
//   g++ -O2 -std=c++17 -o build/mine_lexicon tools/mine_lexicon.cpp
//   build/mine_lexicon --lexicon data/lexicon.txt --out build/lexicon_candidates.tsv --budget 120000000 --min-freq 15 --min-full 30 --min-coh 1.3 --min-ent 1.3 --files ~/dev/corpus/text/corpus_*.txt
//   （--probe "词1,词2" 可强制纳入指定词并打印 ngram 指标）
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

inline uint64_t Mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

inline bool IsCjk(uint32_t c) { return c >= 0x4E00 && c <= 0x9FFF; }
inline uint64_t Pack2(uint32_t a, uint32_t b) {
    return (uint64_t(a) << 16) | uint64_t(b);
}
inline uint64_t Pack3(uint32_t a, uint32_t b, uint32_t c) {
    return (uint64_t(a) << 32) | (uint64_t(b) << 16) | uint64_t(c);
}

// 0 为空槽；key 永远非零（汉字码位都 >= 0x4E00）。
struct FlatCounter {
    std::vector<uint64_t> keys;
    std::vector<uint32_t> vals;
    size_t mask = 0, sz = 0;

    void Init(size_t cap) {
        size_t n = 1;
        while (n < cap) n <<= 1;
        keys.assign(n, 0);
        vals.assign(n, 0);
        mask = n - 1;
        sz = 0;
    }
    void Add(uint64_t k, uint32_t v = 1) {
        if ((sz + 1) * 10 >= keys.size() * 7) Grow();
        size_t i = Mix(k) & mask;
        while (true) {
            uint64_t kk = keys[i];
            if (!kk) { keys[i] = k; vals[i] = v; ++sz; return; }
            if (kk == k) { vals[i] += v; return; }
            i = (i + 1) & mask;
        }
    }
    uint32_t Get(uint64_t k) const {
        if (keys.empty()) return 0;
        size_t i = Mix(k) & mask;
        while (true) {
            uint64_t kk = keys[i];
            if (!kk) return 0;
            if (kk == k) return vals[i];
            i = (i + 1) & mask;
        }
    }
    void Grow() {
        std::vector<uint64_t> ok;
        std::vector<uint32_t> ov;
        ok.swap(keys);
        ov.swap(vals);
        size_t n = ok.size() * 2;
        keys.assign(n, 0);
        vals.assign(n, 0);
        mask = n - 1;
        sz = 0;
        for (size_t i = 0; i < ok.size(); ++i) {
            if (ok[i]) Add(ok[i], ov[i]);
        }
    }
};

std::string EncodeWord(const uint32_t* cps, int len) {
    std::string s;
    for (int i = 0; i < len; ++i) {
        uint32_t c = cps[i];
        if (c < 0x80) {
            s.push_back(char(c));
        } else if (c < 0x800) {
            s.push_back(char(0xC0 | (c >> 6)));
            s.push_back(char(0x80 | (c & 0x3F)));
        } else {
            s.push_back(char(0xE0 | (c >> 12)));
            s.push_back(char(0x80 | ((c >> 6) & 0x3F)));
            s.push_back(char(0x80 | (c & 0x3F)));
        }
    }
    return s;
}

// 把一行 UTF-8 拆成连续 CJK 串，每个串回调 on_run（非 CJK 视为边界）。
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
        if (i + extra >= n + (extra ? 0 : 1)) { break; }
        bool ok = true;
        for (size_t k = 1; k <= extra; ++k) {
            if (i + k >= n) { ok = false; break; }
            unsigned char c = (unsigned char)line[i + k];
            if ((c & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (c & 0x3F);
        }
        if (!ok) { ++i; continue; }
        i += 1 + extra;
        if (IsCjk(cp)) {
            run.push_back(cp);
        } else if (!run.empty()) {
            on_run(run);
            run.clear();
        }
    }
    if (!run.empty()) on_run(run);
}

struct Corpus {
    std::vector<std::string> files;
};

// 轮询每个语料文件，累计读到 budget 个汉字为止（平衡抽样，不被单个大文件吃满）。
template <class Fn>
size_t SampleRuns(const Corpus& c, size_t budget, Fn on_run) {
    std::vector<std::ifstream> ins(c.files.size());
    std::vector<bool> eof(c.files.size(), false);
    for (size_t i = 0; i < c.files.size(); ++i) ins[i].open(c.files[i], std::ios::binary);
    size_t chars = 0;
    bool any = true;
    std::string line;
    while (chars < budget && any) {
        any = false;
        for (size_t i = 0; i < ins.size() && chars < budget; ++i) {
            if (eof[i]) continue;
            for (int k = 0; k < 512; ++k) {
                if (!std::getline(ins[i], line)) { eof[i] = true; break; }
                any = true;
                ForEachRun(line, [&](const std::vector<uint32_t>& run) {
                    chars += run.size();
                    on_run(run);
                });
                if (chars >= budget) break;
            }
        }
    }
    return chars;
}

template <class Fn>
size_t FullRuns(const Corpus& c, Fn on_run) {
    size_t chars = 0;
    for (const auto& f : c.files) {
        std::ifstream in(f, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            ForEachRun(line, [&](const std::vector<uint32_t>& run) {
                chars += run.size();
                on_run(run);
            });
        }
    }
    return chars;
}

struct Cand {
    std::string word;
    int len = 0;
    uint64_t key = 0;
    uint32_t sample_freq = 0;
    uint32_t full_freq = 0;
    double coh = 0.0;
    double l_ent = 0.0, r_ent = 0.0;
    bool probe = false;
};

}  // namespace

int main(int argc, char** argv) {
    std::string lex_path, out_path;
    size_t budget = 120000000;
    uint32_t min_freq = 12;
    uint32_t min_full = 40;
    double min_coh = 1.0, min_ent = 0.8;
    std::vector<std::string> files, probes;
    std::string probe_arg;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--lexicon") lex_path = next();
        else if (a == "--out") out_path = next();
        else if (a == "--budget") budget = std::stoull(next());
        else if (a == "--min-freq") min_freq = (uint32_t)std::stoul(next());
        else if (a == "--min-full") min_full = (uint32_t)std::stoul(next());
        else if (a == "--min-coh") min_coh = std::stod(next());
        else if (a == "--min-ent") min_ent = std::stod(next());
        else if (a == "--probe") probe_arg = next();
        else if (a == "--files") { while (i + 1 < argc && argv[i + 1][0] != '-') files.push_back(argv[++i]); }
        else { std::cerr << "unknown arg " << a << "\n"; return 2; }
    }
    if (lex_path.empty() || out_path.empty() || files.empty()) {
        std::cerr << "usage: mine_lexicon --lexicon <lexicon.txt> --out <cands.tsv> "
                     "--files <corpus.txt>... [--budget N] [--min-freq N] [--min-full N] "
                     "[--min-coh X] [--min-ent X]\n";
        return 2;
    }

    std::unordered_set<std::string> lex;
    {
        std::ifstream in(lex_path);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            size_t t1 = line.find('\t');
            if (t1 == std::string::npos) continue;
            size_t t2 = line.find('\t', t1 + 1);
            std::string w = line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1);
            if (!w.empty() && w[0] == '\xEF' && w.size() >= 3) w = w.substr(3);
            if (!w.empty()) lex.insert(w);
        }
    }
    std::cerr << "lexicon words: " << lex.size() << "\n";

    Corpus corpus{files};
    FlatCounter m2, m3;
    m2.Init(1 << 22);
    m3.Init(1 << 24);
    std::array<uint32_t, 65536> cf{};
    cf.fill(0);

    // ---- pass 1: sample 2/3-gram counts + char freq ----
    size_t N = SampleRuns(corpus, budget, [&](const std::vector<uint32_t>& run) {
        size_t L = run.size();
        for (size_t i = 0; i < L; ++i) {
            cf[run[i]]++;
            if (i + 1 < L) m2.Add(Pack2(run[i], run[i + 1]));
            if (i + 2 < L) m3.Add(Pack3(run[i], run[i + 1], run[i + 2]));
        }
    });
    double dN = double(N);
    std::cerr << "sample chars: " << N << "  2-gram keys: " << m2.sz
              << "  3-gram keys: " << m3.sz << "\n";

    std::vector<Cand> cands;
    std::unordered_map<uint64_t, uint32_t> idx2, idx3;

    auto try_add = [&](uint64_t key, int len, uint32_t freq, double coh) {
        if (freq < min_freq || coh < min_coh) return;
        uint16_t c[3];
        if (len == 2) { c[0] = key >> 16; c[1] = key & 0xFFFF; }
        else { c[0] = key >> 32; c[1] = (key >> 16) & 0xFFFF; c[2] = key & 0xFFFF; }
        uint32_t cp[3] = {c[0], c[1], len == 3 ? uint32_t(c[2]) : 0u};
        std::string w = EncodeWord(cp, len);
        if (lex.count(w)) return;
        Cand cd;
        cd.word = w; cd.len = len; cd.key = key; cd.sample_freq = freq; cd.coh = coh;
        uint32_t idx = (uint32_t)cands.size();
        cands.push_back(std::move(cd));
        if (len == 2) idx2[key] = idx; else idx3[key] = idx;
    };

    for (size_t i = 0; i < m2.keys.size(); ++i) {
        uint64_t k = m2.keys[i];
        if (!k) continue;
        uint32_t f = m2.vals[i];
        if (f < min_freq) continue;
        uint32_t f1 = cf[k >> 16], f2 = cf[k & 0xFFFF];
        if (!f1 || !f2) continue;
        double coh = std::log10(double(f) * dN / (double(f1) * double(f2)));
        try_add(k, 2, f, coh);
    }
    for (size_t i = 0; i < m3.keys.size(); ++i) {
        uint64_t k = m3.keys[i];
        if (!k) continue;
        uint32_t f = m3.vals[i];
        if (f < min_freq) continue;
        uint32_t c0 = k >> 32, c1 = (k >> 16) & 0xFFFF, c2 = k & 0xFFFF;
        uint32_t f0 = cf[c0], f2 = cf[c2];
        uint32_t f12 = m2.Get(Pack2(c1, c2)), f01 = m2.Get(Pack2(c0, c1));
        if (!f0 || !f2 || !f12 || !f01) continue;
        double coh = std::min(std::log10(double(f) * dN / (double(f0) * double(f12))),
                              std::log10(double(f) * dN / (double(f01) * double(f2))));
        try_add(k, 3, f, coh);
    }
    std::cerr << "candidates after freq+cohesion: " << cands.size() << "\n";

    // 探针：不管阈值，强制把指定词纳入统计流程，最后单独打印它的各项指标。
    // 用来回答「这个词为什么没挖出来」——是频次不够、凝固度不够还是边界熵不够。
    std::vector<std::pair<std::string, std::vector<uint32_t>>> probe_words;
    {
        size_t pos = 0;
        while (pos < probe_arg.size()) {
            size_t comma = probe_arg.find(',', pos);
            std::string w = probe_arg.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            pos = comma == std::string::npos ? probe_arg.size() : comma + 1;
            if (w.empty()) continue;
            std::vector<uint32_t> cps;
            for (size_t k = 0; k < w.size();) {
                unsigned char b = (unsigned char)w[k];
                uint32_t cp = 0; size_t extra = 0;
                if (b < 0x80) { cp = b; extra = 0; }
                else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; extra = 1; }
                else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; extra = 2; }
                else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; extra = 3; }
                for (size_t j = 1; j <= extra && k + j < w.size(); ++j) cp = (cp << 6) | ((unsigned char)w[k + j] & 0x3F);
                k += 1 + extra; cps.push_back(cp);
            }
            if (cps.size() == 2 || cps.size() == 3) probe_words.push_back({w, cps});
        }
    }
    for (auto& pw : probe_words) {
        auto& c = pw.second;
        uint64_t key = c.size() == 2 ? Pack2(c[0], c[1]) : Pack3(c[0], c[1], c[2]);
        uint32_t freq = c.size() == 2 ? m2.Get(key) : m3.Get(key);
        double coh = 0.0;
        if (freq && c.size() == 2) {
            coh = std::log10(double(freq) * dN / (double(cf[c[0]]) * double(cf[c[1]])));
        } else if (freq) {
            uint32_t f12 = m2.Get(Pack2(c[1], c[2])), f01 = m2.Get(Pack2(c[0], c[1]));
            if (cf[c[0]] && cf[c[2]] && f12 && f01)
                coh = std::min(std::log10(double(freq) * dN / (double(cf[c[0]]) * double(f12))),
                               std::log10(double(freq) * dN / (double(f01) * double(cf[c[2]]))));
        }
        std::unordered_map<uint64_t, uint32_t>::iterator it = c.size() == 2 ? idx2.find(key) : idx3.find(key);
        if (it == (c.size() == 2 ? idx2.end() : idx3.end())) {
            Cand cd;
            cd.word = pw.first; cd.len = (int)c.size(); cd.key = key; cd.sample_freq = freq; cd.coh = coh;
            cd.probe = true;
            uint32_t idx = (uint32_t)cands.size();
            cands.push_back(std::move(cd));
            if (c.size() == 2) idx2[key] = idx; else idx3[key] = idx;
        } else {
            cands[it->second].probe = true;
        }
    }

    // 候选太多时只对频次最高的前 25 万算边界熵，省内存
    if (cands.size() > 250000) {
        std::vector<uint32_t> order(cands.size());
        for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
        std::nth_element(order.begin(), order.begin() + 250000, order.end(),
                         [&](uint32_t a, uint32_t b) { return cands[a].sample_freq > cands[b].sample_freq; });
        order.resize(250000);
        std::vector<Cand> keep;
        keep.reserve(order.size());
        idx2.clear(); idx3.clear();
        for (uint32_t oi : order) {
            Cand c = std::move(cands[oi]);
            uint32_t idx = (uint32_t)keep.size();
            if (c.len == 2) idx2[c.key] = idx; else idx3[c.key] = idx;
            keep.push_back(std::move(c));
        }
        cands.swap(keep);
        std::cerr << "trimmed to top " << cands.size() << " by freq for entropy\n";
    }

    // ---- pass 2: boundary entropy on the same sample ----
    // key = (idx << 33) | (side << 32) | neighbor(16bit; 0 = 句读边界)
    std::unordered_map<uint64_t, uint32_t> nb;
    nb.reserve(cands.size() * 24);
    SampleRuns(corpus, budget, [&](const std::vector<uint32_t>& run) {
        size_t L = run.size();
        for (size_t i = 0; i < L; ++i) {
            if (i + 1 < L) {
                auto it = idx2.find(Pack2(run[i], run[i + 1]));
                if (it != idx2.end()) {
                    uint32_t idx = it->second;
                    uint16_t left = i > 0 ? (uint16_t)run[i - 1] : 0;
                    uint16_t right = i + 2 < L ? (uint16_t)run[i + 2] : 0;
                    nb[((uint64_t)idx << 33) | (0ULL << 32) | left]++;
                    nb[((uint64_t)idx << 33) | (1ULL << 32) | right]++;
                }
            }
            if (i + 2 < L) {
                auto it = idx3.find(Pack3(run[i], run[i + 1], run[i + 2]));
                if (it != idx3.end()) {
                    uint32_t idx = it->second;
                    uint16_t left = i > 0 ? (uint16_t)run[i - 1] : 0;
                    uint16_t right = i + 3 < L ? (uint16_t)run[i + 3] : 0;
                    nb[((uint64_t)idx << 33) | (0ULL << 32) | left]++;
                    nb[((uint64_t)idx << 33) | (1ULL << 32) | right]++;
                }
            }
        }
    });
    std::vector<uint32_t> totL(cands.size(), 0), totR(cands.size(), 0);
    for (const auto& kv : nb) {
        uint32_t idx = kv.first >> 33;
        if ((kv.first >> 32) & 1ULL) totR[idx] += kv.second; else totL[idx] += kv.second;
    }
    for (const auto& kv : nb) {
        uint32_t idx = kv.first >> 33;
        bool right = ((kv.first >> 32) & 1ULL) != 0;
        uint32_t tot = right ? totR[idx] : totL[idx];
        if (tot == 0) continue;
        double p = double(kv.second) / double(tot);
        double e = -p * std::log2(p);
        if (right) cands[idx].r_ent += e; else cands[idx].l_ent += e;
    }
    nb.clear();
    nb.rehash(0);

    // ---- pass 3: full-corpus count for candidates passing entropy ----
    // 先按熵剪一刀，减少全语料扫描的查表量
    std::vector<Cand> keep;
    keep.reserve(cands.size());
    for (auto& c : cands) {
        if (c.probe || (c.l_ent >= min_ent && c.r_ent >= min_ent)) keep.push_back(std::move(c));
    }
    cands.swap(keep);
    idx2.clear(); idx3.clear();
    for (uint32_t i = 0; i < cands.size(); ++i) {
        if (cands[i].len == 2) idx2[cands[i].key] = i; else idx3[cands[i].key] = i;
    }
    std::cerr << "candidates after entropy filter: " << cands.size()
              << "  scanning full corpus...\n";

    size_t Nfull = FullRuns(corpus, [&](const std::vector<uint32_t>& run) {
        size_t L = run.size();
        for (size_t i = 0; i < L; ++i) {
            if (i + 1 < L) {
                auto it = idx2.find(Pack2(run[i], run[i + 1]));
                if (it != idx2.end()) cands[it->second].full_freq++;
            }
            if (i + 2 < L) {
                auto it = idx3.find(Pack3(run[i], run[i + 1], run[i + 2]));
                if (it != idx3.end()) cands[it->second].full_freq++;
            }
        }
    });
    std::cerr << "full corpus chars: " << Nfull << "\n";

    for (const auto& c : cands) {
        if (c.probe) {
            std::fprintf(stderr, "[probe] %s sample_freq=%u full_freq=%u coh=%.3f l_ent=%.3f r_ent=%.3f\n",
                         c.word.c_str(), c.sample_freq, c.full_freq, c.coh, c.l_ent, c.r_ent);
        }
    }
    std::vector<uint32_t> order;
    for (uint32_t i = 0; i < cands.size(); ++i) {
        if (cands[i].full_freq >= min_full) order.push_back(i);
    }
    std::sort(order.begin(), order.end(),
              [&](uint32_t a, uint32_t b) { return cands[a].full_freq > cands[b].full_freq; });

    FILE* fp = std::fopen(out_path.c_str(), "w");
    if (!fp) { std::cerr << "cannot write " << out_path << "\n"; return 1; }
    std::fprintf(fp, "#word\tsample_freq\tfull_freq\tcohesion\tleft_ent\tright_ent\n");
    for (uint32_t i : order) {
        const Cand& c = cands[i];
        std::fprintf(fp, "%s\t%u\t%u\t%.3f\t%.3f\t%.3f\n", c.word.c_str(),
                     c.sample_freq, c.full_freq, c.coh, c.l_ent, c.r_ent);
    }
    std::fclose(fp);
    std::cerr << "wrote " << order.size() << " candidates to " << out_path << "\n";
    return 0;
}

// 大鹏输入法 ngram 构建器（C++ 加速版）
//
// 与 tools/build_word_bigram.py 的统计口径完全一致：
//   1. 用词典做 unigram 最大概率分词（单字惩罚 single_pen）；
//   2. 统计相邻词对 / 前 tri_top 词的三元组；
//   3. PMI（三元组用条件 PMI）+ 次数收缩，只保留 score > 0；
//   4. 输出 word_bigram.bin / word_trigram.bin（hash48 + u16 量化分数）。
//
// 只是把分词与计数搬到 C++，用扁平哈希表代替 Python Counter，使 5 亿字规模
// 能在几分钟内完成、内存可控。旧版 Python 脚本保留作为参考实现。
// 分词得到的 token 序列写临时文件再流式读回，避免 11 亿 token（4.5 GB）常驻内存。
//
// 编译：
//   mkdir -p build && g++ -O3 -std=c++20 -o build/ngram_builder tools/ngram_builder.cpp
// 用法与 build_word_bigram.py 基本一致（语料需为纯文本，一行一段）：
//   build/ngram_builder --corpus a.txt b.txt --lexicon data/lexicon.txt
//       --out data/word_bigram.bin --tri-out data/word_trigram.bin
//       --max-chars 500000000 --min-count 12 --tri-top 30000 ...

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <numeric>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

constexpr uint32_t WDBG_MAGIC = 0x47424457;  // "WDBG"
constexpr uint32_t WDTG_MAGIC = 0x47544457;  // "WDTG"
constexpr uint32_t WUNI_MAGIC = 0x494E5557;  // "WUNI"：词频 unigram
constexpr uint32_t WDBG_VERSION = 2;
constexpr uint64_t HASH48_MASK = (1ULL << 48) - 1;
constexpr double SCORE_SCALE = 8192.0;
constexpr uint32_t SCORE_Q_MAX = 65535;
constexpr uint64_t FNV_OFFSET = 14695981039346656037ULL;
constexpr uint64_t FNV_PRIME = 1099511628211ULL;
constexpr uint64_t EMPTY_KEY = ~0ULL;

inline bool is_cjk(uint32_t o) {
    return (o >= 0x4E00 && o <= 0x9FFF) || (o >= 0x3400 && o <= 0x4DBF) ||
           (o >= 0xF900 && o <= 0xFAFF);
}

// 透明哈希：允许用 string_view 直接查 unordered_map<string, ...>，避免分词
// 时每个候选词都分配临时 string。
struct SvHash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
    size_t operator()(const std::string& s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
};
struct SvEq {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept {
        return a == b;
    }
};

struct FlatCounter {
    std::vector<uint64_t> keys;
    std::vector<uint32_t> vals;
    size_t mask = 0;
    size_t used = 0;

    static inline uint64_t mix(uint64_t x) {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }

    void init(size_t cap_pow2) {
        keys.assign(cap_pow2, EMPTY_KEY);
        vals.assign(cap_pow2, 0);
        mask = cap_pow2 - 1;
        used = 0;
    }

    void rehash(size_t ncap) {
        std::vector<uint64_t> ok = std::move(keys);
        std::vector<uint32_t> ov = std::move(vals);
        init(ncap);
        for (size_t i = 0; i < ok.size(); ++i) {
            if (ok[i] == EMPTY_KEY) continue;
            uint64_t k = ok[i];
            size_t idx = mix(k) & mask;
            while (keys[idx] != EMPTY_KEY) idx = (idx + 1) & mask;
            keys[idx] = k;
            vals[idx] = ov[i];
            ++used;
        }
    }

    inline void add(uint64_t k) {
        if ((used + 1) * 10 >= keys.size() * 7) rehash(keys.size() * 2);
        size_t idx = mix(k) & mask;
        while (true) {
            uint64_t kk = keys[idx];
            if (kk == EMPTY_KEY) {
                keys[idx] = k;
                vals[idx] = 1;
                ++used;
                return;
            }
            if (kk == k) {
                ++vals[idx];
                return;
            }
            idx = (idx + 1) & mask;
        }
    }

    inline uint32_t get(uint64_t k) const {
        size_t idx = mix(k) & mask;
        while (true) {
            uint64_t kk = keys[idx];
            if (kk == EMPTY_KEY) return 0;
            if (kk == k) return vals[idx];
            idx = (idx + 1) & mask;
        }
    }
};

struct Args {
    std::vector<std::string> corpus;
    std::string lexicon = "data/lexicon.txt";
    std::string out = "data/word_bigram.bin";
    std::string tri_out;
    long long max_chars = 30000000;
    int max_word_len = 4;
    double seg_cost = 100.0;
    double single_pen = 350.0;
    long long vocab_top = 150000;
    long long min_count = 20;
    double shift = 10.0;
    long long max_pairs = 1200000;
    long long tri_top = 15000;
    long long tri_min_count = 8;
    double tri_shift = 10.0;
    long long max_triples = 800000;
    long long uni_min_count = 2;   // 只出现 1 次的词 score=log10(1)=0，纯噪声，不入库
    std::string uni_out;
    std::string probe = "中国 人民,中国 人们,的 时候";
    std::string probe_tri = "现在 几点 了,明天 见 吧,这是 我 的";
};

bool parse_args(int argc, char** argv, Args& a) {
    for (int i = 1; i < argc; ++i) {
        std::string k = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "缺少参数值: " << name << "\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (k == "--corpus") {
            while (i + 1 < argc && argv[i + 1][0] != '-') a.corpus.emplace_back(argv[++i]);
        } else if (k == "--lexicon") a.lexicon = need("--lexicon");
        else if (k == "--out") a.out = need("--out");
        else if (k == "--tri-out") a.tri_out = need("--tri-out");
        else if (k == "--uni-out") a.uni_out = need("--uni-out");
        else if (k == "--max-chars") a.max_chars = std::atoll(need("--max-chars"));
        else if (k == "--max-word-len") a.max_word_len = std::atoi(need("--max-word-len"));
        else if (k == "--seg-cost") a.seg_cost = std::atof(need("--seg-cost"));
        else if (k == "--single-pen") a.single_pen = std::atof(need("--single-pen"));
        else if (k == "--vocab-top") a.vocab_top = std::atoll(need("--vocab-top"));
        else if (k == "--min-count") a.min_count = std::atoll(need("--min-count"));
        else if (k == "--shift") a.shift = std::atof(need("--shift"));
        else if (k == "--max-pairs") a.max_pairs = std::atoll(need("--max-pairs"));
        else if (k == "--tri-top") a.tri_top = std::atoll(need("--tri-top"));
        else if (k == "--tri-min-count") a.tri_min_count = std::atoll(need("--tri-min-count"));
        else if (k == "--tri-shift") a.tri_shift = std::atof(need("--tri-shift"));
        else if (k == "--max-triples") a.max_triples = std::atoll(need("--max-triples"));
        else if (k == "--uni-min-count") a.uni_min_count = std::atoll(need("--uni-min-count"));
        else if (k == "--probe") a.probe = need("--probe");
        else if (k == "--probe-tri") a.probe_tri = need("--probe-tri");
        else if (k == "--format") need("--format");
        else if (k == "-h" || k == "--help") {
            std::cout << "用法: ngram_builder --corpus a.txt ... [--lexicon L] [--out BIN] "
                         "[--tri-out BIN] [--uni-out BIN] [--max-chars N] [--vocab-top N] [--min-count N] "
                         "[--max-pairs N] [--tri-top N] [--tri-min-count N] [--max-triples N] "
                         "[--uni-min-count N]\n";
            std::exit(0);
        } else {
            std::cerr << "未知参数: " << k << "\n";
            return false;
        }
    }
    return !a.corpus.empty();
}

struct Builder {
    Args args;
    std::unordered_map<std::string, double, SvHash, SvEq> vocab;
    std::unordered_map<std::string, int, SvHash, SvEq> word_id;
    std::vector<std::string> words;
    std::vector<int64_t> counts;
    long long total_tokens = 0;

    /* token 序列落磁盘再流式读回：19 亿字语料约 11 亿 token，全放内存要 4.5 GB，
       和词对/三元组哈希表叠加会 OOM。写盘只多占 ~4.5 GB 磁盘、不增内存。 */
    static constexpr size_t kSeqChunk = 1u << 20;
    std::FILE* seq_fp = nullptr;
    std::string seq_path;
    std::vector<int32_t> seq_buf;

    void seq_open() {
        seq_path = args.out + ".seq.tmp";
        seq_fp = std::fopen(seq_path.c_str(), "wb+");
        if (!seq_fp) {
            std::cerr << "无法创建临时序列文件: " << seq_path << "\n";
            std::exit(1);
        }
        seq_buf.reserve(kSeqChunk);
    }

    void seq_flush() {
        if (seq_buf.empty()) return;
        if (std::fwrite(seq_buf.data(), sizeof(int32_t), seq_buf.size(), seq_fp) !=
            seq_buf.size()) {
            std::cerr << "写入临时序列文件失败: " << seq_path << "\n";
            std::exit(1);
        }
        seq_buf.clear();
    }

    void seq_push(int32_t v) {
        seq_buf.push_back(v);
        if (seq_buf.size() >= kSeqChunk) seq_flush();
    }

    void seq_close() {
        if (seq_fp) {
            std::fclose(seq_fp);
            seq_fp = nullptr;
        }
        if (!seq_path.empty()) {
            std::remove(seq_path.c_str());
            seq_path.clear();
        }
    }

    void load_lexicon() {
        std::ifstream f(args.lexicon);
        if (!f) {
            std::cerr << "无法打开词典: " << args.lexicon << "\n";
            std::exit(1);
        }
        std::string line;
        while (std::getline(f, line)) {
            // parts = line.split("\t")，至少 3 段
            size_t p1 = line.find('\t');
            if (p1 == std::string::npos) continue;
            size_t p2 = line.find('\t', p1 + 1);
            if (p2 == std::string::npos) continue;
            size_t p3 = line.find('\t', p2 + 1);
            std::string word = line.substr(p1 + 1, p2 - p1 - 1);
            if (word.empty()) continue;
            // 长度按 Unicode 码点计
            size_t ncp = 0;
            for (unsigned char c : word)
                if ((c & 0xC0) != 0x80) ++ncp;
            if (static_cast<int>(ncp) > args.max_word_len) continue;
            std::string ws = line.substr(p2 + 1, (p3 == std::string::npos ? std::string::npos : p3 - p2 - 1));
            double w;
            try {
                w = std::stod(ws);
            } catch (...) {
                continue;
            }
            auto it = vocab.find(word);
            if (it == vocab.end())
                vocab.emplace(word, w);
            else if (w > it->second)
                it->second = w;
        }
    }

    inline int intern(std::string_view tok) {
        auto it = word_id.find(tok);
        if (it != word_id.end()) return it->second;
        int id = static_cast<int>(words.size());
        words.emplace_back(tok);
        counts.push_back(0);
        word_id.emplace(words.back(), id);
        return id;
    }

    void segment_run(const std::string& run, std::vector<int>& out) {
        int n = static_cast<int>(run.size() / 3);
        // DP 数组复用，避免每段分配
        static thread_local std::vector<double> best;
        static thread_local std::vector<int> back;
        best.assign(n + 1, 0.0);
        back.assign(n + 1, 1);
        const char* data = run.data();
        for (int i = 1; i <= n; ++i) {
            int maxl = std::min(args.max_word_len, i);
            double bestv = -1e18;
            int bi = 1;
            for (int l = 1; l <= maxl; ++l) {
                std::string_view sv(data + (i - l) * 3, l * 3);
                auto it = vocab.find(sv);
                double w;
                if (it != vocab.end()) {
                    w = it->second;
                } else {
                    if (l != 1) continue;
                    w = 150.0;
                }
                if (l == 1) w -= args.single_pen;
                double v = best[i - l] + w - args.seg_cost;
                if (v > bestv) {
                    bestv = v;
                    bi = l;
                }
            }
            best[i] = bestv;
            back[i] = bi;
        }
        int i = n;
        out.clear();
        while (i > 0) {
            int l = back[i];
            out.push_back(l);
            i -= l;
        }
        std::reverse(out.begin(), out.end());
        // out 现在是每段的字长；从尾部还原切片
        int pos = 0;
        for (int l : out) {
            std::string_view sv(data + pos * 3, l * 3);
            int id = intern(sv);
            ++counts[id];
            seq_push(id);
            ++total_tokens;
            pos += l;
        }
    }

    void tokenize() {
        std::vector<int> lens;
        long long total_chars = 0;
        for (const auto& path : args.corpus) {
            std::ifstream f(path, std::ios::binary);
            if (!f) {
                std::cerr << "无法打开语料: " << path << "\n";
                std::exit(1);
            }
            std::string line;
            long long file_chars = 0;
            long long file_lines = 0;
            while (std::getline(f, line)) {
                if ((++file_lines & 0x1FFFFF) == 0) {
                    std::cout << "  ... " << path << " 已扫 " << file_lines << " 行，"
                              << file_chars << " 汉字" << std::endl;
                }
                // 解码 UTF-8，找出 CJK 连续段
                size_t i = 0, n = line.size();
                bool in_run = false;
                size_t run_start = 0;
                long long line_cjk = 0;
                std::vector<std::pair<size_t, size_t>> runs;
                while (i < n) {
                    unsigned char b = static_cast<unsigned char>(line[i]);
                    uint32_t cp;
                    size_t len;
                    if (b < 0x80) { cp = b; len = 1; }
                    else if ((b >> 5) == 6 && i + 1 < n) {
                        cp = ((b & 0x1F) << 6) | (line[i + 1] & 0x3F); len = 2;
                    } else if ((b >> 4) == 14 && i + 2 < n) {
                        cp = ((b & 0x0F) << 12) | ((line[i + 1] & 0x3F) << 6) | (line[i + 2] & 0x3F); len = 3;
                    } else if ((b >> 3) == 30 && i + 3 < n) {
                        cp = ((b & 0x07) << 18) | ((line[i + 1] & 0x3F) << 12) |
                             ((line[i + 2] & 0x3F) << 6) | (line[i + 3] & 0x3F); len = 4;
                    } else { i += 1; continue; }
                    if (is_cjk(cp)) {
                        if (!in_run) { in_run = true; run_start = i; }
                        ++line_cjk;
                    } else if (in_run) {
                        in_run = false;
                        runs.emplace_back(run_start, i);
                    }
                    i += len;
                }
                if (in_run) runs.emplace_back(run_start, n);
                if (line_cjk == 0) continue;
                total_chars += line_cjk;
                file_chars += line_cjk;
                for (auto [s, e] : runs) {
                    if ((e - s) / 3 < 2) continue;
                    segment_run(line.substr(s, e - s), lens);
                    seq_push(-1);
                }
                if (args.max_chars > 0 && total_chars >= args.max_chars) break;
            }
            std::cout << "  已读 " << path << "：" << file_chars << " 汉字" << std::endl;
            if (args.max_chars > 0 && total_chars >= args.max_chars) break;
        }
        std::cout << "第一遍分词完成：汉字 " << total_chars << "，token " << total_tokens
                  << "，不同词 " << words.size() << std::endl;
    }

    struct PairEntry { uint32_t a, b, c; double score; };
    struct TriEntry { uint32_t a, b, c, n; double score; };

    static std::vector<int> top_ids(const std::vector<int64_t>& counts, long long top) {
        std::vector<int> order(counts.size());
        std::iota(order.begin(), order.end(), 0);
        long long lim = std::min<long long>(top, static_cast<long long>(counts.size()));
        std::stable_sort(order.begin(), order.end(),
                         [&](int x, int y) { return counts[x] > counts[y]; });
        order.resize(lim);
        return order;
    }

    static void write_u32(std::FILE* f, uint32_t v) {
        unsigned char b[4] = {static_cast<unsigned char>(v & 0xFF),
                              static_cast<unsigned char>((v >> 8) & 0xFF),
                              static_cast<unsigned char>((v >> 16) & 0xFF),
                              static_cast<unsigned char>((v >> 24) & 0xFF)};
        std::fwrite(b, 1, 4, f);
    }

    struct Rec { uint64_t h; uint16_t q; };
    static void write_bin(const std::string& path, uint32_t magic, std::vector<Rec>& recs) {
        std::sort(recs.begin(), recs.end(),
                  [](const Rec& x, const Rec& y) { return x.h < y.h; });
        for (size_t i = 1; i < recs.size(); ++i) {
            if (recs[i].h == recs[i - 1].h) {
                std::cerr << "48 位 hash 截断碰撞: " << std::hex << recs[i].h << "\n";
                std::exit(1);
            }
        }
        std::FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) {
            std::cerr << "无法写入: " << path << "\n";
            std::exit(1);
        }
        write_u32(f, magic);
        write_u32(f, WDBG_VERSION);
        write_u32(f, static_cast<uint32_t>(recs.size()));
        for (const auto& r : recs) {
            unsigned char b[8];
            for (int k = 0; k < 6; ++k) b[k] = static_cast<unsigned char>((r.h >> (8 * k)) & 0xFF);
            b[6] = static_cast<unsigned char>(r.q & 0xFF);
            b[7] = static_cast<unsigned char>((r.q >> 8) & 0xFF);
            std::fwrite(b, 1, 8, f);
        }
        std::fclose(f);
    }

    static uint16_t quantize(double score) {
        long long q = std::llround(score * SCORE_SCALE);
        if (q < 0) q = 0;
        if (q > SCORE_Q_MAX) {
            std::cout << "警告: 分数 " << score << " 超出 u16 量化上限，已截断\n";
            q = SCORE_Q_MAX;
        }
        return static_cast<uint16_t>(q);
    }

    int run() {
        std::cout << "读取词典: " << args.lexicon << "\n";
        load_lexicon();
        seq_open();
        std::cout << "分词词表: " << vocab.size() << " 条（≤" << args.max_word_len << " 字）\n";
        std::cout << "第一遍分词（上限 " << args.max_chars << " 汉字）...\n";
        tokenize();

        /* 词频 unigram：与 bigram/trigram 同款 8 字节记录，分数 = log10(出现次数)。
           整句解码优先用它替代词典里过时的词频；word 的 hash 用 FNV-1a64(UTF-8)。 */
        if (!args.uni_out.empty()) {
            std::vector<Rec> urecs;
            urecs.reserve(words.size());
            for (size_t i = 0; i < words.size(); ++i) {
                if (counts[i] < args.uni_min_count) continue;
                uint64_t hh = FNV_OFFSET;
                for (unsigned char ch : words[i]) { hh ^= ch; hh *= FNV_PRIME; }
                urecs.push_back({hh & HASH48_MASK,
                                 quantize(std::log10(static_cast<double>(counts[i])))});
            }
            write_bin(args.uni_out, WUNI_MAGIC, urecs);
            long long usize = 0;
            {
                std::FILE* f = std::fopen(args.uni_out.c_str(), "rb");
                if (f) { std::fseek(f, 0, SEEK_END); usize = std::ftell(f); std::fclose(f); }
            }
            std::cout << "已生成: " << args.uni_out << "（" << urecs.size() << " 词，"
                      << (usize / 1048576.0) << " MB）\n";
        }

        int nwords = static_cast<int>(words.size());
        std::cout << "第二遍统计词对（前 " << args.vocab_top << " 词）"
                  << (args.tri_out.empty() ? "" : " + 三元组（前 " + std::to_string(args.tri_top) + " 词）")
                  << "...\n";
        std::vector<uint8_t> allowed(nwords, 0), tri_allowed(nwords, 0);
        for (int id : top_ids(counts, args.vocab_top)) allowed[id] = 1;
        bool want_tri = !args.tri_out.empty();
        if (want_tri)
            for (int id : top_ids(counts, args.tri_top)) tri_allowed[id] = 1;

        FlatCounter pairs, triples;
        pairs.init(1u << 22);
        if (want_tri) triples.init(1u << 22);
        long long total_pairs = 0;
        int prev = -1, prev2 = -1;
        seq_flush();
        std::rewind(seq_fp);
        std::vector<int32_t> rbuf(kSeqChunk);
        for (;;) {
            size_t got = std::fread(rbuf.data(), sizeof(int32_t), rbuf.size(), seq_fp);
            for (size_t ri = 0; ri < got; ++ri) {
                int32_t cur = rbuf[ri];
                if (cur < 0) { prev = prev2 = -1; continue; }
                if (prev >= 0 && allowed[prev] && allowed[cur]) {
                    pairs.add(static_cast<uint64_t>(prev) * nwords + cur);
                    ++total_pairs;
                }
                if (want_tri && prev2 >= 0 && tri_allowed[prev2] && tri_allowed[prev] &&
                    tri_allowed[cur]) {
                    triples.add((static_cast<uint64_t>(prev2) * nwords + prev) * nwords + cur);
                }
                prev2 = prev;
                prev = cur;
            }
            if (got < rbuf.size()) break;
        }
        std::cout << "不同词对 " << pairs.used << "，参与统计的相邻对 " << total_pairs << std::endl;
        if (want_tri) std::cout << "不同三元组 " << triples.used << std::endl;

        // 关闭并删除临时序列文件，给评分/写盘留内存
        seq_close();

        std::cout << "计算 PMI...\n";
        double logn = total_pairs > 0 ? std::log10(static_cast<double>(total_pairs)) : 0.0;
        std::vector<PairEntry> pscores;
        pscores.reserve(1 << 20);
        std::unordered_map<uint64_t, std::pair<double, uint32_t>> score_map;
        for (size_t i = 0; i < pairs.keys.size(); ++i) {
            if (pairs.keys[i] == EMPTY_KEY) continue;
            uint32_t c = pairs.vals[i];
            if (static_cast<long long>(c) < args.min_count) continue;
            uint64_t key = pairs.keys[i];
            uint32_t a = static_cast<uint32_t>(key / nwords);
            uint32_t b = static_cast<uint32_t>(key % nwords);
            int64_t ca = counts[a], cb = counts[b];
            if (ca <= 0 || cb <= 0) continue;
            double pmi = std::log10(static_cast<double>(c)) + logn -
                         std::log10(static_cast<double>(ca)) - std::log10(static_cast<double>(cb));
            double score = pmi * (static_cast<double>(c) / (static_cast<double>(c) + args.shift));
            if (score <= 0.0) continue;
            pscores.push_back({a, b, c, score});
            score_map.emplace(key, std::make_pair(score, c));
        }
        std::cout << "正搭配词对 " << pscores.size() << std::endl;

        // 写 bigram：先按次数/分数裁剪，再按 hash 排序
        std::vector<size_t> order(pscores.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](size_t x, size_t y) {
            if (pscores[x].c != pscores[y].c) return pscores[x].c > pscores[y].c;
            return pscores[x].score > pscores[y].score;
        });
        size_t keep = order.size();
        if (args.max_pairs > 0 && keep > static_cast<size_t>(args.max_pairs))
            keep = static_cast<size_t>(args.max_pairs);
        std::vector<Rec> recs;
        recs.reserve(keep);
        for (size_t i = 0; i < keep; ++i) {
            const auto& e = pscores[order[i]];
            // FNV-1a(a + '\x01' + b)，与 Python fnv1a64(concat) 一致
            uint64_t hh = FNV_OFFSET;
            for (unsigned char ch : words[e.a]) { hh ^= ch; hh *= FNV_PRIME; }
            hh ^= 1; hh *= FNV_PRIME;
            for (unsigned char ch : words[e.b]) { hh ^= ch; hh *= FNV_PRIME; }
            recs.push_back({hh & HASH48_MASK, quantize(e.score)});
        }
        write_bin(args.out, WDBG_MAGIC, recs);
        long long size = 0;
        {
            std::FILE* f = std::fopen(args.out.c_str(), "rb");
            if (f) { std::fseek(f, 0, SEEK_END); size = std::ftell(f); std::fclose(f); }
        }
        std::cout << "已生成: " << args.out << "（" << recs.size() << " 条，"
                  << (size / 1048576.0) << " MB）\n";

        // 最强搭配 top10
        std::vector<size_t> byscore(pscores.size());
        std::iota(byscore.begin(), byscore.end(), 0);
        std::sort(byscore.begin(), byscore.end(),
                  [&](size_t x, size_t y) { return pscores[x].score > pscores[y].score; });
        if (!byscore.empty()) {
            std::cout << "最强搭配:\n";
            for (size_t i = 0; i < std::min<size_t>(10, byscore.size()); ++i) {
                const auto& e = pscores[byscore[i]];
                char buf[256];
                std::snprintf(buf, sizeof(buf), "  %s|%s  score=%.2f count=%u\n",
                              words[e.a].c_str(), words[e.b].c_str(), e.score, e.c);
                std::cout << buf;
            }
        }
        // 抽查词对
        {
            std::string item;
            std::stringstream ss(args.probe);
            while (std::getline(ss, item, ',')) {
                std::string w1, w2, extra;
                std::stringstream ls(item);
                if (!(ls >> w1 >> w2) || (ls >> extra)) continue;
                auto ia = word_id.find(w1), ib = word_id.find(w2);
                auto hit = score_map.end();
                if (ia != word_id.end() && ib != word_id.end()) {
                    uint64_t key = static_cast<uint64_t>(ia->second) * nwords + ib->second;
                    hit = score_map.find(key);
                }
                char buf[512];
                if (hit != score_map.end())
                    std::snprintf(buf, sizeof(buf), "  抽查 %s|%s score=%.2f count=%u\n",
                                  w1.c_str(), w2.c_str(), hit->second.first, hit->second.second);
                else
                    std::snprintf(buf, sizeof(buf), "  抽查 %s|%s 未收录\n", w1.c_str(), w2.c_str());
                std::cout << buf;
            }
        }

        if (want_tri) {
            std::cout << "计算三元条件 PMI...\n";
            std::vector<TriEntry> tscores;
            tscores.reserve(1 << 20);
            std::unordered_map<uint64_t, std::pair<double, uint32_t>> tri_map;
            for (size_t i = 0; i < triples.keys.size(); ++i) {
                if (triples.keys[i] == EMPTY_KEY) continue;
                uint32_t n = triples.vals[i];
                if (static_cast<long long>(n) < args.tri_min_count) continue;
                uint64_t key = triples.keys[i];
                uint32_t c = static_cast<uint32_t>(key % nwords);
                uint64_t rest = key / nwords;
                uint32_t b = static_cast<uint32_t>(rest % nwords);
                uint32_t a = static_cast<uint32_t>(rest / nwords);
                int64_t cb = counts[b];
                uint32_t c_ab = pairs.get(static_cast<uint64_t>(a) * nwords + b);
                uint32_t c_bc = pairs.get(static_cast<uint64_t>(b) * nwords + c);
                if (cb <= 0 || c_ab == 0 || c_bc == 0) continue;
                double pmi = std::log10(static_cast<double>(n)) + std::log10(static_cast<double>(cb)) -
                             std::log10(static_cast<double>(c_ab)) - std::log10(static_cast<double>(c_bc));
                double score = pmi * (static_cast<double>(n) / (static_cast<double>(n) + args.tri_shift));
                if (score <= 0.0) continue;
                tscores.push_back({a, b, c, n, score});
                tri_map.emplace(key, std::make_pair(score, n));
            }
            std::cout << "正搭配三元组 " << tscores.size() << std::endl;
            std::vector<size_t> torder(tscores.size());
            std::iota(torder.begin(), torder.end(), 0);
            std::sort(torder.begin(), torder.end(), [&](size_t x, size_t y) {
                if (tscores[x].n != tscores[y].n) return tscores[x].n > tscores[y].n;
                return tscores[x].score > tscores[y].score;
            });
            size_t tkeep = torder.size();
            if (args.max_triples > 0 && tkeep > static_cast<size_t>(args.max_triples))
                tkeep = static_cast<size_t>(args.max_triples);
            std::vector<Rec> trecs;
            trecs.reserve(tkeep);
            for (size_t i = 0; i < tkeep; ++i) {
                const auto& e = tscores[torder[i]];
                uint64_t hh = FNV_OFFSET;
                for (unsigned char ch : words[e.a]) { hh ^= ch; hh *= FNV_PRIME; }
                hh ^= 1; hh *= FNV_PRIME;
                for (unsigned char ch : words[e.b]) { hh ^= ch; hh *= FNV_PRIME; }
                hh ^= 1; hh *= FNV_PRIME;
                for (unsigned char ch : words[e.c]) { hh ^= ch; hh *= FNV_PRIME; }
                trecs.push_back({hh & HASH48_MASK, quantize(e.score)});
            }
            write_bin(args.tri_out, WDTG_MAGIC, trecs);
            long long tsize = 0;
            {
                std::FILE* f = std::fopen(args.tri_out.c_str(), "rb");
                if (f) { std::fseek(f, 0, SEEK_END); tsize = std::ftell(f); std::fclose(f); }
            }
            std::cout << "已生成: " << args.tri_out << "（" << trecs.size() << " 条，"
                      << (tsize / 1048576.0) << " MB）\n";
            std::vector<size_t> tby(tscores.size());
            std::iota(tby.begin(), tby.end(), 0);
            std::sort(tby.begin(), tby.end(),
                      [&](size_t x, size_t y) { return tscores[x].score > tscores[y].score; });
            if (!tby.empty()) {
                std::cout << "最强三元搭配:\n";
                for (size_t i = 0; i < std::min<size_t>(10, tby.size()); ++i) {
                    const auto& e = tscores[tby[i]];
                    char buf[256];
                    std::snprintf(buf, sizeof(buf), "  %s|%s|%s  score=%.2f count=%u\n",
                                  words[e.a].c_str(), words[e.b].c_str(), words[e.c].c_str(),
                                  e.score, e.n);
                    std::cout << buf;
                }
            }
            std::string item;
            std::stringstream ss(args.probe_tri);
            while (std::getline(ss, item, ',')) {
                std::string w1, w2, w3, extra;
                std::stringstream ls(item);
                if (!(ls >> w1 >> w2 >> w3) || (ls >> extra)) continue;
                auto ia = word_id.find(w1), ib = word_id.find(w2), ic = word_id.find(w3);
                auto hit = tri_map.end();
                if (ia != word_id.end() && ib != word_id.end() && ic != word_id.end()) {
                    uint64_t key = (static_cast<uint64_t>(ia->second) * nwords + ib->second) * nwords + ic->second;
                    hit = tri_map.find(key);
                }
                char buf[512];
                if (hit != tri_map.end())
                    std::snprintf(buf, sizeof(buf), "  三元抽查 %s|%s|%s score=%.2f count=%u\n",
                                  w1.c_str(), w2.c_str(), w3.c_str(), hit->second.first, hit->second.second);
                else
                    std::snprintf(buf, sizeof(buf), "  三元抽查 %s|%s|%s 未收录\n", w1.c_str(), w2.c_str(), w3.c_str());
                std::cout << buf;
            }
        }
        return 0;
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    Args args;
    if (!parse_args(argc, argv, args)) {
        std::cerr << "需要 --corpus\n";
        return 1;
    }
    Builder b;
    b.args = args;
    return b.run();
}

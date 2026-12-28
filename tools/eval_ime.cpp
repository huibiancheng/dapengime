// eval_ime.cpp —— 批量跑真实引擎（ime_query_unified）的评测执行器（P0 评测基线）
//
// 读 cases TSV（由 tools/eval_ime.py 生成）：
//   kind  id  mode  ctx  input  gold
//   kind=sent : ime_query_unified(input) 取 top16，同时取原始整句 n-best
//               （full/typo 用 ime_query_sentence，abbrev/mixed 用
//                ime_query_abbrev_sentence）以及 whole_word 短路标记；
//   kind=word : ime_query(input, IME_QUERY_EXACT, 9) 取候选列表（词级 top1/top9）。
// ctx 非空 → 先 ime_learn(eng, "", ctx, 1.0f) 把上一句灌进 recent_words，
// 让引擎内部的神经重排拿到上下文；不同 ctx 会重开引擎（上下文不可单独清空）。
//
// 输出 TSV：
//   kind id mode ctx_flag gold input n rank nbest_rank ww ww_top ab_top top1
//
// 用法: build/eval_ime <data_dir> <cases.tsv> <out.tsv>
// 编译需带 -DDAPENGIME_HAVE_RERANK 并链接 onnxruntime（见 tools/eval_ime.py）。

#include "ime_core.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<std::string> SplitTabs(const std::string& line) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t pos = line.find('\t', start);
        if (pos == std::string::npos) {
            out.push_back(line.substr(start));
            break;
        }
        out.push_back(line.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

int FindRank(const ImeCandidate* c, int n, const std::string& gold) {
    for (int i = 0; i < n; ++i) {
        if (gold == c[i].word) return i + 1;
    }
    return 0;
}

struct EnginePaths {
    std::string fst, keys, cand;
};

ImeEngine* OpenEngine(const EnginePaths& p) {
    ImeEngine* e = ime_open(p.fst.c_str(), p.keys.c_str(), p.cand.c_str(), nullptr);
    if (!e) {
        std::fprintf(stderr, "ime_open failed: %s\n", ime_last_error());
    }
    return e;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s <data_dir> <cases.tsv> <out.tsv>\n", argv[0]);
        return 1;
    }
    const std::string data_dir = argv[1];
    EnginePaths paths;
    paths.fst = data_dir + "/base.fst";
    paths.keys = data_dir + "/keys.bin";
    paths.cand = data_dir + "/candidates.bin";

    std::ifstream fin(argv[2]);
    if (!fin) {
        std::fprintf(stderr, "cannot open cases: %s\n", argv[2]);
        return 1;
    }
    FILE* fout = std::fopen(argv[3], "w");
    if (!fout) {
        std::fprintf(stderr, "cannot open out: %s\n", argv[3]);
        return 1;
    }

    ImeEngine* eng_nc = OpenEngine(paths);
    if (!eng_nc) return 1;

    ImeEngine* eng_ctx = nullptr;
    std::string cur_ctx;

    std::string line;
    long long cases = 0, failed = 0;
    while (std::getline(fin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        auto f = SplitTabs(line);
        if (f.size() < 6) {
            std::fprintf(stderr, "bad case line: %s\n", line.c_str());
            ++failed;
            continue;
        }
        const std::string& kind = f[0];
        const std::string& id = f[1];
        const std::string& mode = f[2];
        const std::string& ctx = f[3];
        const std::string& input = f[4];
        const std::string& gold = f[5];

        if (kind == "word") {
            ImeCandidate w[9];
            const int n = ime_query(eng_nc, input.c_str(), IME_QUERY_EXACT, 0, 9, w);
            const int rank = FindRank(w, n, gold);
            std::fprintf(fout, "word\t%s\t%s\t0\t%s\t%s\t%d\t%d\t0\t0\t0\t0\t%s\n",
                         id.c_str(), mode.c_str(), gold.c_str(), input.c_str(),
                         n, rank, n > 0 ? w[0].word : "");
            ++cases;
            continue;
        }

        ImeEngine* e = eng_nc;
        if (!ctx.empty()) {
            if (!eng_ctx || ctx != cur_ctx) {
                if (eng_ctx) ime_close(eng_ctx);
                eng_ctx = OpenEngine(paths);
                if (!eng_ctx) return 1;
                /* 把上一句原文作为"最近用词"灌进引擎（pinyin 传空串不会写入
                   用户词库：WordFitsPinyinLearn("") 为 false），供神经重排取
                   RerankContextOf 用。 */
                ime_learn(eng_ctx, "", ctx.c_str(), 1.0f);
                cur_ctx = ctx;
            }
            e = eng_ctx;
        }

        ImeCandidate u[16];
        const int un = ime_query_unified(e, input.c_str(), 16, u);
        const int rank = FindRank(u, un, gold);

        ImeCandidate nb[16];
        int nbn = 0;
        if (mode == "abbrev" || mode == "mixed") {
            nbn = ime_query_abbrev_sentence(e, input.c_str(), 16, nb);
        } else {
            nbn = ime_query_sentence(e, input.c_str(), 16, nb);
        }
        int nbest_rank = FindRank(nb, nbn, gold);
        /* full/mixed 输入也可能落进声母整句分支，合并取更好的名次 */
        if (mode != "abbrev" && mode != "mixed") {
            ImeCandidate abn[16];
            const int abn_n = ime_query_abbrev_sentence(e, input.c_str(), 16, abn);
            const int r2 = FindRank(abn, abn_n, gold);
            if (r2 > 0 && (nbest_rank == 0 || r2 < nbest_rank)) nbest_rank = r2;
        }

        /* whole_word：整串拼音被一个词典词吃完（unified 会把它置顶） */
        ImeCandidate ph[2];
        const int pn = ime_query_phrase(e, input.c_str(), 2, ph);
        const int in_len = (int)input.size();
        const bool ww = pn > 0 && ph[0].pinyin_len > 0 &&
                        ph[0].pinyin_len == in_len;
        const bool ww_top = ww && un > 0 && gold != u[0].word &&
                            std::strcmp(u[0].word, ph[0].word) == 0;

        /* 简拼整词键吃满整串（abbrev/mixed 的"整词短路"） */
        ImeCandidate ab[2];
        const int abn1 = ime_query_abbrev(e, input.c_str(), 2, ab);
        const bool ab_whole = abn1 > 0 && ab[0].pinyin_len == in_len;
        const bool ab_top = ab_whole && un > 0 && gold != u[0].word &&
                            std::strcmp(u[0].word, ab[0].word) == 0;

        std::fprintf(fout, "sent\t%s\t%s\t%d\t%s\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n",
                     id.c_str(), mode.c_str(), ctx.empty() ? 0 : 1,
                     gold.c_str(), input.c_str(), un, rank, nbest_rank,
                     ww ? 1 : 0, ww_top ? 1 : 0, ab_top ? 1 : 0,
                     un > 0 ? u[0].word : "");
        ++cases;
    }

    std::fprintf(stderr, "cases=%lld bad_lines=%lld\n", cases, failed);
    if (eng_ctx) ime_close(eng_ctx);
    ime_close(eng_nc);
    std::fclose(fout);
    return failed == 0 ? 0 : 2;
}

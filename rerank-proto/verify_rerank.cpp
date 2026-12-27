// verify_rerank.cpp — load the neural reranker and score a TSV pool, printing
// one line of scores per case, to compare against the Python reference.
//
// usage: ./verify_rerank <model_dir> <pool.tsv>
// pool.tsv line: id \t context \t cand1 \t cand2 \t ...
// output line:   id <space-separated scores with high precision>
#include "ime_rerank.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <model_dir> <pool.tsv>\n", argv[0]);
        return 2;
    }
    void* rr = NeuralRerankOpen(argv[1]);
    if (!rr) {
        std::fprintf(stderr, "failed to load reranker from %s\n", argv[1]);
        return 1;
    }
    std::FILE* f = std::fopen(argv[2], "r");
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", argv[2]);
        NeuralRerankClose(rr);
        return 1;
    }
    char line[65536];
    while (std::fgets(line, sizeof(line), f)) {
        // strip trailing newline
        size_t n = std::strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (n == 0) continue;
        // split by tab
        std::vector<std::string> fields;
        char* start = line;
        char* p = line;
        while (true) {
            if (*p == '\t' || *p == '\0') {
                fields.emplace_back(start, static_cast<size_t>(p - start));
                if (*p == '\0') break;
                start = p + 1;
            }
            ++p;
        }
        if (fields.size() < 3) continue;  // need id + context + >=1 candidate
        const std::string id = fields[0];
        const std::string context = fields[1];
        std::vector<std::string> cands(fields.begin() + 2, fields.end());
        std::vector<float> scores;
        if (!NeuralRerankScore(rr, context, cands, scores)) {
            std::fprintf(stderr, "score fail: %s\n", id.c_str());
            NeuralRerankClose(rr);
            return 1;
        }
        std::printf("%s", id.c_str());
        for (float s : scores) std::printf(" %.9g", static_cast<double>(s));
        std::printf("\n");
    }
    std::fclose(f);
    NeuralRerankClose(rr);
    return 0;
}
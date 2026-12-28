// dump_nbest.cpp — for each pinyin line in an inputs file, dump ime_query_sentence
// n-best candidates as JSON lines, for the Python rerank prototype to score.
//
// usage: ./dump_nbest <data_dir> <inputs_file> [max_results]
//   inputs_file: one pinyin string per line (4..32 chars, lowercase)
// output: {"py":..., "n":..., "candidates":[...], "weights":[...]}

#include "ime_core.h"
#include <cstdio>
#include <cstdlib>
#include <string>

static std::string json_escape(const char* s) {
    std::string out;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
        else if (c >= 0x20) { out += (char)c; }  // UTF-8 passes through
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <data_dir> <inputs_file> [max_results]\n", argv[0]);
        return 1;
    }
    std::string data = argv[1];
    const char* inputs_file = argv[2];
    int maxr = argc > 3 ? atoi(argv[3]) : 10;
    if (maxr > 64) maxr = 64;

    ImeEngine* e = ime_open((data + "/base.fst").c_str(),
                            (data + "/keys.bin").c_str(),
                            (data + "/candidates.bin").c_str(), nullptr);
    if (!e) { fprintf(stderr, "open fail: %s\n", ime_last_error()); return 1; }

    FILE* fin = fopen(inputs_file, "r");
    if (!fin) { fprintf(stderr, "cannot open %s\n", inputs_file); ime_close(e); return 1; }

    static ImeCandidate buf[64];
    char line[256];
    while (fgets(line, sizeof(line), fin)) {
        std::string py;
        for (char* p = line; *p; ++p) {
            if (*p == '\n' || *p == '\r') break;
            py += *p;
        }
        if (py.empty()) continue;
        int n = ime_query_sentence(e, py.c_str(), maxr, buf);
        printf("{\"py\":\"%s\",\"n\":%d,\"candidates\":[", json_escape(py.c_str()).c_str(), n);
        for (int i = 0; i < n; ++i) {
            if (i) printf(",");
            std::string esc = json_escape(buf[i].word);
            printf("\"%s\"", esc.c_str());
        }
        printf("],\"weights\":[");
        for (int i = 0; i < n; ++i) { if (i) printf(","); printf("%.4f", buf[i].weight); }
        printf("]}\n");
    }
    fclose(fin);
    ime_close(e);
    return 0;
}

// test_rerank_e2e.cpp — end-to-end test of the neural reranker integrated
// into ime_query_unified. Opens the real engine from a data dir (which must
// contain reranker/{lm_step.ort,model.json,vocab.json}), queries a set of
// pinyin strings through the unified path, and prints the top candidates.
//
// usage: ./test_rerank_e2e <data_dir>
//
// Part A (empty context): the model should lift 电视机 / 限购 to the top and
//   the dict-frequency guard should keep 一起吃哈 / 模糊搜索 intact.
// Part B (with context): ime_learn feeds recent_words; the reranker uses
//   them as left context.

#include "ime_core.h"
#include <cstdio>
#include <string>

static void show(ImeEngine* e, const char* py, int top) {
    ImeCandidate buf[16];
    int n = ime_query_unified(e, py, 12, buf);
    printf("== %s ==\n", py);
    for (int i = 0; i < n && i < top; ++i) {
        printf("  #%d  %s  (w=%.3f)\n", i, buf[i].word, buf[i].weight);
    }
    if (n == 0) printf("  (no candidates)\n");
}

int main(int argc, char** argv) {
    std::string data = argc > 1 ? argv[1] : "../data";
    ImeEngine* e = ime_open((data + "/base.fst").c_str(),
                            (data + "/keys.bin").c_str(),
                            (data + "/candidates.bin").c_str(), nullptr);
    if (!e) { fprintf(stderr, "open fail: %s\n", ime_last_error()); return 1; }

    printf("---- Part A: empty context ----\n");
    show(e, "dianshiji", 6);              /* expect 电视机 top */
    show(e, "aodifayanren", 5);           /* expect 奥迪发言人 top (guard) */
    show(e, "shangweiquxiaoxiangou", 5);  /* expect 尚未取消限购 top */
    show(e, "yiqichiha", 5);              /* expect 一起吃哈 top (guard) */
    show(e, "mohusousuo", 5);             /* expect 模糊搜索 top */

    printf("---- Part B: with learned context ----\n");
    ime_learn(e, "jintian", "今天", 1.0f);
    ime_learn(e, "women", "我们", 1.0f);
    show(e, "tianqizhenhao", 5);          /* context 今天 我们 -> 天气真好 */
    show(e, "yiqubar", 5);                /* context-aware reading */

    ime_close(e);
    return 0;
}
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

    /* Part C：连续上屏 12 个词（>8），验证重排上下文取的是「最近 8 个」而不是
       「最旧 8 个」。配 DAPENGIME_RERANK_DEBUG=1 跑，[rerank] ctx= 应打印
       杭州 成都 武汉 西安 南京 苏州 厦门 青岛（最近 8 个，旧→新）；
       修复前的旧实现会从 rbegin 取，打印成 北京 上海 广州 深圳 杭州 成都 武汉 西安。 */
    printf("---- Part C: >8 words, context must be the MOST RECENT 8 ----\n");
    ime_learn(e, "beijing",  "北京", 1.0f);   /* 旧，应被挤出上下文 */
    ime_learn(e, "shanghai", "上海", 1.0f);   /* 旧 */
    ime_learn(e, "guangzhou","广州", 1.0f);   /* 旧 */
    ime_learn(e, "shenzhen", "深圳", 1.0f);   /* 旧 */
    ime_learn(e, "hangzhou", "杭州", 1.0f);   /* ┐ */
    ime_learn(e, "chengdu",  "成都", 1.0f);   /* │ 最近 8 个 */
    ime_learn(e, "wuhan",    "武汉", 1.0f);   /* │ */
    ime_learn(e, "xian",     "西安", 1.0f);   /* │ */
    ime_learn(e, "nanjing",  "南京", 1.0f);   /* │ */
    ime_learn(e, "suzhou",   "苏州", 1.0f);   /* │ */
    ime_learn(e, "xiamen",   "厦门", 1.0f);   /* │ */
    ime_learn(e, "qingdao",  "青岛", 1.0f);   /* ┘ 最新 */
    show(e, "tianqizhenhao", 3);          /* 触发一次重排，debug 打印 ctx */

    ime_close(e);
    return 0;
}
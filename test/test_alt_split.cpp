/* test_alt_split.cpp — xian/xi'an 备选切分（默认开启）与手打 ' 端到端断言
 *
 * 备选切分已内置于 DecodeSentence 单词 DP（默认生效）：合法整音节 u 若可拆成
 * 两个合法音节 u1+u2 且词典在键 u 下有精确 2 字词，就把这些 2 字词挂进当前
 * 位置（吃 1 个音节格、按 2 字词计分），由后续神经模型按上下文排序。
 *
 * 覆盖：
 *   - woyaoxian  两种读法同屏：「我要西安」与「我要先」
 *   - woyaoxiankan 右上下文「看」让模型把「我要先看」排在「我要西安看」前
 *   - woyaoxianzai 右上下文「在」让模型把「我要现在」排第一，且保留「西安在」
 *   - woyaoqie   qie→qi|e 拆出「我要企鹅」，不混入「我要起哦/期哦/企哦」软碎片
 *   - 手打 ' 不被忽略：woyaoxi'an 首位「我要西安」、woyaoqi'e 有「我要企鹅」、
 *     xi'an 有「西安」、bu'yao 有「不要」
 *   - 显式 ' 仍按用户边界走完整链路（含整句与重排），不是被当成非拼音输入丢掉
 *
 * 工作目录约定：仓库根目录（run_tests.* 会先 cd 过去）。
 */
#include "ime_core.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(cond)) {                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            ++g_fail;                                                      \
        }                                                                  \
    } while (0)

static std::vector<std::string> Query(ImeEngine* eng, const char* in) {
    ImeCandidate c[64];
    int n = ime_query_unified(eng, in, 64, c);
    std::vector<std::string> out;
    for (int i = 0; i < n; ++i) out.push_back(c[i].word);
    return out;
}

/* 返回下标，-1 表示不在候选中 */
static int Rank(const std::vector<std::string>& cand, const char* word) {
    for (size_t i = 0; i < cand.size(); ++i) {
        if (cand[i] == word) return (int)i;
    }
    return -1;
}

int main() {
    ImeEngine* eng = ime_open("data/base.fst", "data/keys.bin",
                              "data/candidates.bin", "build/test_alt_split_user.txt");
    if (!eng) {
        printf("      [SKIP] ime_open failed - alt split checks skipped\n");
        return 0;
    }

    /* 1) 备选切分默认生效：同一音节格的两种读法都进候选 */
    const auto xian = Query(eng, "woyaoxian");
    CHECK(!xian.empty());
    CHECK(Rank(xian, "我要西安") >= 0);
    CHECK(Rank(xian, "我要先") >= 0);

    /* 2) 右上下文让模型按上下文排序 */
    const auto xiankan = Query(eng, "woyaoxiankan");
    CHECK(!xiankan.empty());
    const int r_xiankan = Rank(xiankan, "我要先看");
    const int r_xiankan_alt = Rank(xiankan, "我要西安看");
    CHECK(r_xiankan >= 0 && r_xiankan_alt >= 0 && r_xiankan < r_xiankan_alt);

    const auto xianzai = Query(eng, "woyaoxianzai");
    CHECK(!xianzai.empty() && xianzai[0] == "我要现在");
    CHECK(Rank(xianzai, "我要西安在") >= 0 || Rank(xianzai, "我要西安再") >= 0);

    /* 3) qie→qi|e：出「我要企鹅」，不混入两音节各拆单字的软碎片 */
    const auto qie = Query(eng, "woyaoqie");
    CHECK(!qie.empty());
    const int r_qie = Rank(qie, "我要企鹅");
    CHECK(r_qie >= 0);
    CHECK(r_qie >= 0 && r_qie < Rank(qie, "我要切"));
    CHECK(Rank(qie, "我要起哦") < 0);
    CHECK(Rank(qie, "我要期哦") < 0);
    CHECK(Rank(qie, "我要企哦") < 0);

    /* 4) 手打 ' 不被忽略：走整句/重排链路，边界照常生效 */
    const auto manual_sent = Query(eng, "woyaoxi'an");
    CHECK(!manual_sent.empty());
    CHECK(manual_sent[0] == "我要西安");
    CHECK(Rank(manual_sent, "我要西岸") >= 0);

    const auto manual_qie = Query(eng, "woyaoqi'e");
    CHECK(Rank(manual_qie, "我要企鹅") >= 0);

    const auto manual_xi = Query(eng, "xi'an");
    CHECK(Rank(manual_xi, "西安") >= 0);
    CHECK(Rank(manual_xi, "西岸") >= 0);

    const auto manual_bu = Query(eng, "bu'yao");
    CHECK(Rank(manual_bu, "不要") >= 0);

    ime_close(eng);
    printf("[test_alt_split] %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}

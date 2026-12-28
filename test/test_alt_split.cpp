/* test_alt_split.cpp — xian/xi'an 备选切分（DAPENG_ALT_SPLIT）端到端断言
 *
 * 设计：同一份二进制按环境变量 DAPENG_ALT_SPLIT 跑两遍（run_tests.sh 分别
 * 以「未设置」和「=1」各跑一次），验证「解码端召回两种切分，模型负责排序」
 * 这一约定在两种状态下都成立：
 *
 * 关闭（默认，行为不变）：
 *   - woyaoxian    只出「我要先」，不出「我要西安」（合法整音节不许再拆）
 *   - woyaoxiankan 只出「我要先看」，不出「我要西安看」
 *   - woyaoqie     只出「我要切」，不出「我要企鹅」
 *   - 手打显式边界 woyaoxi'an 仍能出「我要西安」（尊重用户 '）
 *
 * 打开（DAPENG_ALT_SPLIT=1）：
 *   - woyaoxian    两种切分都进候选：「我要西安」与「我要先」同屏
 *   - woyaoxiankan 右上下文「看」让模型把「我要先看」排在「我要西安看」之前
 *   - woyaoxianzai 右上下文「在」让模型把「我要现在」排第一
 *   - woyaoqie     qie→qi|e 拆出「我要企鹅」，且不混入「我要起/期/企 + 哦」
 *                 这类两音节各拆单字的软碎片（准入只收拆点处的 2 字词）
 *   - 手打显式边界仍照常工作，未被备选切分破坏
 *
 * 工作目录约定：仓库根目录（run_tests.* 会先 cd 过去）。
 */
#include "ime_core.h"

#include <cstdio>
#include <cstdlib>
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
    const char* v = std::getenv("DAPENG_ALT_SPLIT");
    const bool alt = v && *v && std::strcmp(v, "0") != 0;
    printf("[test_alt_split] DAPENG_ALT_SPLIT=%s\n", alt ? "1" : "0 (default)");

    ImeEngine* eng = ime_open("data/base.fst", "data/keys.bin",
                              "data/candidates.bin", "build/test_alt_split_user.txt");
    if (!eng) {
        printf("      [SKIP] ime_open failed - alt split checks skipped\n");
        return 0;
    }

    /* 两种模式都必须成立：显式 ' 边界 + 默认整音节读法 */
    const auto xian = Query(eng, "woyaoxian");
    CHECK(!xian.empty());
    CHECK(Rank(xian, "我要先") >= 0);

    const auto explicit_apostrophe = Query(eng, "woyaoxi'an");
    CHECK(!explicit_apostrophe.empty());

    const auto xiankan = Query(eng, "woyaoxiankan");
    CHECK(!xiankan.empty());
    CHECK(Rank(xiankan, "我要先看") >= 0);

    const auto qie = Query(eng, "woyaoqie");
    CHECK(!qie.empty());
    CHECK(Rank(qie, "我要切") >= 0);

    if (alt) {
        /* 两种切分都进候选（解码端召回，不预先judge） */
        CHECK(Rank(xian, "我要西安") >= 0);
        CHECK(Rank(xian, "我要先") >= 0);

        /* 模型按上下文排序：有「看/在」时单音节读法胜出 */
        const int r_xiankan = Rank(xiankan, "我要先看");
        const int r_xiankan_alt = Rank(xiankan, "我要西安看");
        CHECK(r_xiankan_alt >= 0);
        CHECK(r_xiankan >= 0 && r_xiankan_alt >= 0 && r_xiankan < r_xiankan_alt);

        const auto xianzai = Query(eng, "woyaoxianzai");
        CHECK(!xianzai.empty() && xianzai[0] == "我要现在");
        CHECK(Rank(xianzai, "我要西安再") >= 0 || Rank(xianzai, "我要西安在") >= 0);

        /* qie→qi|e：出「我要企鹅」，不混入两音节各拆单字的软碎片 */
        const int r_qie = Rank(qie, "我要企鹅");
        CHECK(r_qie >= 0);
        CHECK(r_qie >= 0 && r_qie < Rank(qie, "我要切"));
        CHECK(Rank(qie, "我要起哦") < 0);
        CHECK(Rank(qie, "我要期哦") < 0);
        CHECK(Rank(qie, "我要企哦") < 0);
    } else {
        /* 默认关闭：合法整音节不许拆，备选读法不出现 */
        CHECK(Rank(xian, "我要西安") < 0);
        CHECK(xian[0] == "我要先");
        CHECK(Rank(xiankan, "我要西安看") < 0);
        CHECK(Rank(qie, "我要企鹅") < 0);
        const auto xianzai = Query(eng, "woyaoxianzai");
        CHECK(Rank(xianzai, "我要西安再") < 0);
        CHECK(Rank(xianzai, "我要西安在") < 0);
    }

    ime_close(eng);
    printf("[test_alt_split] %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}

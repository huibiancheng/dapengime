/* 用户词学习链路测试（带断言）：learn 之后，学过的词必须出现在候选里。
 * 用法: test_learn <base.fst> <keys.bin> <candidates.bin> <user.txt>
 * 退出码 0 = 全部通过；1 = 有断言失败。dump 输出保留，便于肉眼检查候选变化。
 */
#include <cstdio>
#include <cstring>

#include "ime_core.h"

static int g_fail = 0;

static void check(bool cond, const char* what) {
    std::printf("%s %s\n", cond ? "[OK]  " : "[FAIL]", what);
    if (!cond) g_fail++;
}

static void dump(const char* tag, ImeEngine* eng, const char* py) {
    ImeCandidate out[12];
    const int n = ime_query_phrase(eng, py, 12, out);
    std::printf("%-16s %d 条:", tag, n);
    for (int i = 0; i < n; ++i) {
        std::printf(" %s(%.0f,c=%d)", out[i].word, out[i].weight, out[i].pinyin_len);
    }
    std::printf("\n");
}

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "用法: test_learn <base.fst> <keys.bin> <candidates.bin> <user.txt>\n");
        return 1;
    }
    ImeEngine* eng = ime_open(argv[1], argv[2], argv[3], argv[4]);
    if (!eng) { std::fprintf(stderr, "打开失败\n"); return 1; }

    dump("学习前 wukai", eng, "wukai");

    /* 模拟用户逐字选：先「五」再「开」 */
    ime_learn(eng, "wu", "五", 1.0f);
    ime_learn(eng, "kai", "开", 1.0f);
    dump("选了五、开", eng, "wukai");

    /* 模拟自动成词（TSF 侧拼出来的组合词） */
    ime_learn(eng, "wukai", "五开", 1.0f);
    dump("成词后再打", eng, "wukai");

    /* 断言：整词学习后，"wukai" 的候选里必须有「五开」 */
    ImeCandidate out[12];
    const int n = ime_query_phrase(eng, "wukai", 12, out);
    bool found = false;
    for (int i = 0; i < n; ++i) {
        if (std::strcmp(out[i].word, "五开") == 0) { found = true; break; }
    }
    check(n > 0, "学习后 wukai 仍有候选");
    check(found, "学习后 wukai 候选包含 五开");

    /* 用户词权重分档回归（渐进加分 + 时间衰减改造后）：
       学一次 = 中频档（<100000，一次手滑不置顶）；
       学两次 = 置顶档（>=100000，确实常用才钉住）。 */
    {
        ImeCandidate o[12];
        const int nn = ime_query_phrase(eng, "wukai", 12, o);
        for (int i = 0; i < nn; ++i) {
            if (std::strcmp(o[i].word, "五开") == 0) {
                check(o[i].weight < 100000.0f,
                      "五开学一次在中频档(<100000, 防手滑不置顶)");
                break;
            }
        }
    }
    ime_learn(eng, "wukai", "五开", 1.0f);   /* 第二次 */
    {
        ImeCandidate o[12];
        const int nn = ime_query_phrase(eng, "wukai", 12, o);
        bool seen = false;
        for (int i = 0; i < nn; ++i) {
            if (std::strcmp(o[i].word, "五开") == 0) {
                seen = true;
                check(o[i].weight >= 100000.0f,
                      "五开学两次进置顶档(>=100000)");
                break;
            }
        }
        check(seen, "五开学两次后仍在候选");
    }

    ime_close(eng);
    std::printf("==== %s（失败 %d 项）====\n", g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
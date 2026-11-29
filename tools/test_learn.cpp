/* 用户词验证：learn 之后 ime_query_phrase 能不能把它置顶（开发用） */
#include <cstdio>
#include <cstring>

#include "../../core/include/ime_core.h"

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

    ime_close(eng);
    return 0;
}

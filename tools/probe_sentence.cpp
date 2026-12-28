// 带着用户词库跑整句组句，用于复现"输入法里和命令行结果不一致"的问题。
// 用法: probe_sentence <base.fst> <keys.bin> <candidates.bin> <user.txt> 拼音 [...]
#include <cstdio>
#include <cstring>
#include "ime_core.h"

int main(int argc, char** argv) {
    if (argc < 6) {
        std::fprintf(stderr,
            "用法: probe_sentence <base.fst> <keys.bin> <candidates.bin> <user.txt> 拼音 [...]\n");
        return 1;
    }
    ImeEngine* eng = ime_open(argv[1], argv[2], argv[3], argv[4]);
    if (!eng) { std::fprintf(stderr, "打开失败: %s\n", ime_last_error()); return 1; }

    for (int i = 5; i < argc; ++i) {
        ImeCandidate out[8];
        const int n = ime_query_sentence(eng, argv[i], 8, out);
        std::printf("[%s] 整句 %d 条:\n", argv[i], n);
        for (int k = 0; k < n; ++k) {
            std::printf("   %-2d %-24s score=%8.2f consume=%d\n",
                        k + 1, out[k].word, out[k].weight, out[k].pinyin_len);
        }
        /* 同时给出词组路径的候选，看看候选窗里实际会显示什么 */
        ImeCandidate ph[8];
        const int pn = ime_query_phrase(eng, argv[i], 8, ph);
        std::printf("   phrase %d 条:", pn);
        for (int k = 0; k < pn; ++k) {
            std::printf(" %s(%.1f,c=%d)", ph[k].word, ph[k].weight, ph[k].pinyin_len);
        }
        std::printf("\n\n");
    }
    ime_close(eng);
    return 0;
}

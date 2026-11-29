/*
 * 词典查询小工具（开发用）
 *
 * 用法: dict_query <base.fst> <keys.bin> <candidates.bin> 拼音 [拼音...]
 * 打印每个拼音键的前 12 个候选，用来快速核对多音字/词组是否进库、排序是否合理。
 */

#include <cstdio>
#include <cstring>

#include "../../core/include/ime_core.h"

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr,
            "用法: dict_query <base.fst> <keys.bin> <candidates.bin> 拼音 [拼音...]\n");
        return 1;
    }
    ImeEngine* eng = ime_open(argv[1], argv[2], argv[3], nullptr);
    if (!eng) {
        std::fprintf(stderr, "打开失败: %s\n", ime_last_error());
        return 1;
    }
    for (int a = 4; a < argc; ++a) {
        const char* py = argv[a];
        ImeCandidate out[16];
        const int n = ime_query(eng, py, IME_QUERY_EXACT, 0, 16, out);
        std::printf("\n[%s] 精确 %d 条:", py, n);
        for (int i = 0; i < n; ++i) {
            std::printf(" %s(%.0f)", out[i].word, out[i].weight);
        }
        std::printf("\n");
    }
    ime_close(eng);
    return 0;
}

/* 整句组句耗时基准
 * 用法: bench_sentence <base.fst> <keys.bin> <candidates.bin>
 * 测三种长度：短句（2~3 词）、中句（4~5 词）、长句（8 词以上），
 * 每个样本跑 200 次取平均与最坏值。
 */
#include <chrono>
#include <cstdio>
#include <cstring>

#include "../../core/include/ime_core.h"

static void bench(ImeEngine* eng, const char* py, int rounds) {
    ImeCandidate out[4];
    double total = 0.0, worst = 0.0;
    const char* got = "(无)";
    static char word[128];
    for (int i = 0; i < rounds; ++i) {
        auto t0 = std::chrono::steady_clock::now();
        int n = ime_query_sentence(eng, py, 4, out);
        auto t1 = std::chrono::steady_clock::now();
        double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
        total += us;
        if (us > worst) worst = us;
        if (i == 0) {
            if (n > 0) {
                std::snprintf(word, sizeof(word), "%s", out[0].word);
                got = word;
            }
        }
    }
    std::printf("%-34s %8.1f us  (最坏 %7.1f us)  %s\n",
                py, total / rounds, worst, got);
}

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "用法: bench_sentence <base.fst> <keys.bin> <candidates.bin>\n");
        return 1;
    }
    ImeEngine* eng = ime_open(argv[1], argv[2], argv[3], nullptr);
    if (!eng) {
        std::fprintf(stderr, "打开失败: %s\n", ime_last_error());
        return 1;
    }
    const char* short_samples[] = {
        "nizaiganma", "woxiangchifan", "zuijinhenmang", "mingtianjian",
    };
    const char* mid_samples[] = {
        "zheshiwodezeren", "xianzaijidianle", "jintiantianqizhenbucuo",
        "womenyiqiquchifanba",
    };
    const char* long_samples[] = {
        "womenmingtianxiawusandiankaihui",
        "wobuzhidaotazaixiangshenme",
        "qingnifasongyixiawenjian",
        "zhegedongxiduoshaoqian",
    };
    std::printf("--- 短句 ---\n");
    for (const char* s : short_samples) bench(eng, s, 200);
    std::printf("--- 中句 ---\n");
    for (const char* s : mid_samples) bench(eng, s, 200);
    std::printf("--- 长句 ---\n");
    for (const char* s : long_samples) bench(eng, s, 200);
    ime_close(eng);
    return 0;
}

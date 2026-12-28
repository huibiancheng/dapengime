/* 模糊查询与音节级容错的耗时基准（开发用） */
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../core/include/ime_core.h"

static void bench(ImeEngine* eng, const char* py, int k, int repeat) {
    ImeCandidate buf[256];
    /* 预热 */
    ime_query(eng, py, IME_QUERY_FUZZY, k, 256, buf);
    auto t0 = std::chrono::steady_clock::now();
    int n = 0;
    for (int i = 0; i < repeat; ++i) {
        n = ime_query(eng, py, IME_QUERY_FUZZY, k, 256, buf);
    }
    auto t1 = std::chrono::steady_clock::now();
    double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / repeat;
    std::printf("%-18s k=%d  %8.1f us  hits=%d  first=%s\n", py, k, us, n,
                n > 0 ? buf[0].word : "-");
}

static void bench_correct(ImeEngine* eng, const char* py, int repeat) {
    ImeCandidate buf[64];
    ime_query_correct(eng, py, 64, buf);
    auto t0 = std::chrono::steady_clock::now();
    int n = 0;
    for (int i = 0; i < repeat; ++i) n = ime_query_correct(eng, py, 64, buf);
    auto t1 = std::chrono::steady_clock::now();
    double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / repeat;
    std::printf("%-18s correct %8.1f us  hits=%d  first=%s\n", py, us, n,
                n > 0 ? buf[0].word : "-");
}

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "用法: bench_fuzzy <base.fst> <keys.bin> <candidates.bin>\n");
        return 1;
    }
    ImeEngine* eng = ime_open(argv[1], argv[2], argv[3], nullptr);
    if (!eng) { std::fprintf(stderr, "打开失败: %s\n", ime_last_error()); return 1; }

    const char* samples[] = {
        "fenghangling", "nihao", "zhongguo", "woxihuan", "jintiantianqi",
        "xianzai", "shanghai", "beijing", "renmin", "daxue",
    };
    for (const char* s : samples) {
        bench(eng, s, 1, 200);
        bench(eng, s, 2, 200);
        bench(eng, s, 3, 100);
        bench_correct(eng, s, 200);
    }
    /* 打错样本 */
    const char* typos[] = {
        "fenghangling", "zhongguor", "jintiantianqi", "womenyiqiqu",
        "xuexiaoo", "shanghaai", "beijng", "renmmin",
    };
    std::printf("--- 打错样本 ---\n");
    for (const char* s : typos) bench_correct(eng, s, 200);
    ime_close(eng);
    return 0;
}

/*
 * 启动性能测试（Windows / Linux 通用，DLL 部分仅 Windows）
 *
 * 用法:
 *   bench_startup <词典目录> [轮数]          测 ime_open 与首批查询
 *   bench_startup --dll <ime_tsf.dll> [轮数]   测 TSF DLL 的 LoadLibrary 开销
 *
 * 三段分开测，因为它们是用户切到输入法时先后发生的三件事：
 *   1) DLL 装载        —— 3.1 MB 映像映射 + 重定位 + DllMain
 *   2) ime_open        —— 词库建映射、用户词库、字级搭配种子
 *   3) 首个按键的查询  —— mmap 的页面第一次被真正触碰（缺页读盘）
 *
 * 注意：只有第一轮是"真冷"的，之后系统文件缓存已经热了。
 * 报告里把第一轮单独列出，其余轮次取中位数。
 */

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../core/include/ime_core.h"

#ifdef _WIN32
#include <windows.h>
#endif

static double NowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(
               steady_clock::now().time_since_epoch()).count();
}

static double Median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

static bool Exists(const std::string& p) {
    FILE* f = std::fopen(p.c_str(), "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

/* ---------------------------------------------------------------- */
/* DLL 装载耗时                                                      */
/* ---------------------------------------------------------------- */
static int BenchDll(const char* path, int rounds) {
#ifdef _WIN32
    wchar_t wide[MAX_PATH] = {0};
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);

    std::printf("== TSF DLL 装载: %s\n", path);
    /* 只测第一次装载：同一进程里重复 LoadLibrary 命中的只是引用计数，测不出东西；
       反复 Load/Free 还可能因为 TSF 的 COM 注册表状态在卸载后残留而出问题。
       想要"冷"的数值请重启后只跑一次。 */
    const double t0 = NowMs();
    HMODULE h = LoadLibraryExW(wide, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    const double t1 = NowMs();
    if (!h) {
        std::printf("  装载失败, GetLastError=%lu\n", GetLastError());
        return 1;
    }
    std::printf("  装载耗时: %7.2f ms\n", t1 - t0);
    (void)rounds;
    return 0;
#else
    (void)path;
    (void)rounds;
    std::printf("DLL 装载测试仅在 Windows 上有意义\n");
    return 0;
#endif
}

/* ---------------------------------------------------------------- */
/* ime_open + 首批查询                                               */
/* ---------------------------------------------------------------- */
static int BenchEngine(const char* dir, int rounds) {
    const std::string d(dir);
    const std::string sep =
        (!d.empty() && (d.back() == '\\' || d.back() == '/')) ? "" : "/";
    const std::string base = d + sep + "base.fst";
    const std::string keys = d + sep + "keys.bin";
    const std::string cand = d + sep + "candidates.bin";
    const std::string seed_txt = d + sep + "bigram_seed.txt";
    const std::string seed_bin = d + sep + "bigram_seed.bin";

    std::printf("== 引擎: %s\n", dir);
    std::printf("   种子文件: %s\n",
                Exists(seed_bin) ? "bigram_seed.bin（mmap）"
                                 : (Exists(seed_txt) ? "bigram_seed.txt（文本解析）"
                                                     : "缺失"));
    if (Exists(seed_bin) && Exists(seed_txt)) {
        std::printf("   注意: 两个种子文件都在，core 优先用 .bin\n");
    }

    std::vector<double> open_ms, first_ms, warm_ms, sent_ms, close_ms;
    for (int i = 0; i < rounds; ++i) {
        const double t0 = NowMs();
        ImeEngine* eng = ime_open(base.c_str(), keys.c_str(), cand.c_str(), nullptr);
        const double t1 = NowMs();
        if (!eng) {
            std::printf("  ime_open 失败: %s\n", ime_last_error());
            return 1;
        }
        open_ms.push_back(t1 - t0);

        /* 首个按键：精确查一个常用词，触发 keys/candidates 的缺页 */
        ImeCandidate buf[32];
        const double t2 = NowMs();
        const int n1 = ime_query(eng, "nihao", IME_QUERY_EXACT, 0, 32, buf);
        const double t3 = NowMs();

        /* 再打一次同样的输入，此时页面已驻留 */
        const double t4 = NowMs();
        ime_query(eng, "nihao", IME_QUERY_EXACT, 0, 32, buf);
        const double t5 = NowMs();

        /* 整句组句是最重的查询路径，单列出来 */
        const double t6 = NowMs();
        const int n2 = ime_query_sentence(eng, "jintianbangnizuodianshenme", 3, buf);
        const double t7 = NowMs();

        first_ms.push_back(t3 - t2);
        warm_ms.push_back(t5 - t4);
        sent_ms.push_back(t7 - t6);

        const double t8 = NowMs();
        ime_close(eng);
        const double t9 = NowMs();
        close_ms.push_back(t9 - t8);

        std::printf("  第 %d 轮: open %6.2f ms | 首查 %5.2f ms (%d 条) | 重查 %5.2f ms | 整句 %5.2f ms (%d 条) | close %5.2f ms\n",
                    i + 1, t1 - t0, t3 - t2, n1, t5 - t4, t7 - t6, n2, t9 - t8);
    }

    std::printf("  ---\n");
    std::printf("  ime_open : 首轮 %6.2f ms / 热态中位 %6.2f ms\n",
                open_ms.front(),
                open_ms.size() > 1 ? Median(std::vector<double>(open_ms.begin() + 1,
                                                               open_ms.end()))
                                   : open_ms.front());
    std::printf("  首次查询 : 首轮 %6.2f ms / 热态中位 %6.2f ms\n",
                first_ms.front(),
                first_ms.size() > 1 ? Median(std::vector<double>(first_ms.begin() + 1,
                                                                first_ms.end()))
                                    : first_ms.front());
    std::printf("  重查     : 热态中位 %6.2f ms\n", Median(warm_ms));
    std::printf("  整句组句 : 热态中位 %6.2f ms\n", Median(sent_ms));
    std::printf("  ime_close: 热态中位 %6.2f ms\n", Median(close_ms));
    std::printf("  一次切应用的开销 = open + close = %6.2f ms\n",
                Median(open_ms) + Median(close_ms));
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
            "用法: bench_startup <词典目录> [轮数]\n"
            "      bench_startup --dll <ime_tsf.dll> [轮数]\n");
        return 1;
    }
    const char* target = argv[1];
    int rounds = 5;
    if (argc > 2) rounds = std::atoi(argv[2]);
    if (rounds < 1) rounds = 1;

    if (std::strcmp(target, "--dll") == 0) {
        if (argc < 3) {
            std::fprintf(stderr, "用法: bench_startup --dll <ime_tsf.dll> [轮数]\n");
            return 1;
        }
        return BenchDll(argv[2], rounds);
    }
    return BenchEngine(target, rounds);
}

/*
 * bench_lite_vs_full —— 单变体基准：启动、整句延迟、常驻内存
 *
 * 用法:
 *   bench_lite_vs_full <词典目录> [轮数]
 *
 *   词典目录需要 base.fst / keys.bin / candidates.bin；
 *   常规版额外用到 word_bigram.bin / word_trigram.bin / word_unigram.bin /
 *   bigram_seed.bin 与 reranker/ 模型目录（缺失时自动降级，数字失去意义）。
 *
 * 编译两个变体分别跑（先常规后 lite，各自独立进程，内存才是干净的）：
 *   常规: g++ -std=c++17 -O2 -Icore/include tools/bench_lite_vs_full.cpp <objs> ...
 *   lite: g++ -std=c++17 -O2 -DDAPENGIME_LITE=1 ...（复测命令见 docs/LITE.md）
 */
#include "ime_core.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static double NowMs() {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

/* 读 /proc/self/status 的 VmHWM（峰值）与 VmRSS（当前），单位 KB */
static bool ReadMem(long* hwm_kb, long* rss_kb) {
    std::FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return false;
    char line[256];
    bool ok = false;
    while (std::fgets(line, sizeof line, f)) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) { *hwm_kb = std::atol(line + 6); ok = true; }
        else if (std::strncmp(line, "VmRSS:", 6) == 0) { *rss_kb = std::atol(line + 6); }
    }
    std::fclose(f);
    return ok;
}

static int QuerySentence(ImeEngine* eng, const char* py, int max_results,
                         ImeCandidate* out) {
    return ime_query_sentence(eng, py, max_results, out);
}

int main(int argc, char** argv) {
    const char* dir = argc > 1 ? argv[1] : "data";
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 3;

    std::string fst = std::string(dir) + "/base.fst";
    std::string keys = std::string(dir) + "/keys.bin";
    std::string cand = std::string(dir) + "/candidates.bin";
    std::string user = std::string(dir) + "/bench_lite_user.txt";

    const char* pys[] = {
        "jintianbangnizuodianshenme",
        "womenyiqiquchifanba",
        "zhongguorenhongminheguo",
        "jintiantq",
        "beijing",
    };

    struct Stats { double open_ms, sent_ms, close_ms; long hwm_kb, rss_kb; };
    Stats st{};

    {
        ImeEngine* eng = ime_open(fst.c_str(), keys.c_str(), cand.c_str(), user.c_str());
        if (!eng) {
            std::printf("  ime_open 失败: %s\n", ime_last_error());
            return 1;
        }
        double t0 = NowMs();
        std::vector<ImeCandidate> out(64);
        int n = QuerySentence(eng, pys[0], 64, out.data());
        st.open_ms = NowMs() - t0;
        (void)n;

        /* 预热后测整句延迟中位 */
        std::vector<double> sent_times;
        for (int r = 0; r < rounds * 4; ++r) {
            const char* py = pys[r % 5];
            t0 = NowMs();
            QuerySentence(eng, py, 64, out.data());
            sent_times.push_back(NowMs() - t0);
        }
        std::sort(sent_times.begin(), sent_times.end());
        st.sent_ms = sent_times[sent_times.size() / 2];

        long hwm = 0, rss = 0;
        ReadMem(&hwm, &rss);
        st.hwm_kb = hwm;
        st.rss_kb = rss;

        t0 = NowMs();
        ime_close(eng);
        st.close_ms = NowMs() - t0;
    }

    std::printf("  变体: %s\n",
#ifdef DAPENGIME_LITE
                "LITE（无重排 / 无 ngram）"
#else
                "FULL（重排 + 全量 ngram）"
#endif
                );
    std::printf("  首查 %.2f ms | 整句延迟中位 %.2f ms | ime_close %.2f ms\n",
                st.open_ms, st.sent_ms, st.close_ms);
    std::printf("  常驻峰值 VmHWM %ld KB | 当前 RSS %ld KB\n", st.hwm_kb, st.rss_kb);
    return 0;
}

/* 逐键输入耗时基准（ImeSession：每次 insert 一个字母后立即 query）
 *
 * 用法: bench_session <data_dir> [rounds]
 * 输出所有按键样本的 p50/p90/p95/p99/max 与最慢按键列表。
 * 用于验证 short-prefix / 误触发纠错 / 模糊搜索 修复前后的尾延迟。
 */
#include "ime_core.h"
#include "ime_session.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

struct Sample {
    double us;
    std::string prefix;
};

static double Percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t idx = (size_t)((v.size() - 1) * p + 0.5);
    if (idx >= v.size()) idx = v.size() - 1;
    return v[idx];
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "用法: bench_session <data_dir> [rounds]\n");
        return 1;
    }
    const std::string dir = argv[1];
    const int rounds = argc > 2 ? std::max(1, std::atoi(argv[2])) : 5;
    const std::string fst = dir + "/base.fst";
    const std::string keys = dir + "/keys.bin";
    const std::string cand = dir + "/candidates.bin";

    ImeEngine* eng = ime_open(fst.c_str(), keys.c_str(), cand.c_str(), nullptr);
    if (!eng) {
        std::fprintf(stderr, "打开失败: %s\n", ime_last_error());
        return 1;
    }
    ImeSession* sess = ime_session_create(eng);

    static const char* const kTyping[] = {
        "nihaoshijie", "woxiangchifan", "mingtianjian", "xianzaijidianle",
        "zheshiwodezeren", "jintiantianqizhenbucuo", "womenyiqiquchifanba",
        "womenmingtianxiawusandiankaihui", "wobuzhidaotazaixiangshenme",
        "qingnifasongyixiawenjian", "zhegedongxiduoshaoqian",
        "zhongguorenmin", "shanghaishizhongxin", "fazhanshiyingdaoli",
        "fenghangling", "mohusousuo", "dongsitong", "shsng",
        "beijingshifandaxue", "xiangshoushenghuo", "zhucedenglu",
        "shoujidiannao", "zheshidiyige", "woshizhongguoren", "chifanlema",
        "zhongwen", "zhongguo", "shijie", "renmin", "diannao", "shouji",
        "xuexiao", "pengyou", "dajiahao", "zaoshanghao", "wanshanghao",
        "zhchshr", "zhuangchuangshuang", "changjianghangzhou",
    };
    const size_t nphrases = sizeof(kTyping) / sizeof(kTyping[0]);

    std::vector<Sample> samples;
    samples.reserve(nphrases * 12 * (size_t)rounds);
    ImeCandidate out[32];

    for (int r = 0; r < rounds; ++r) {
        for (size_t p = 0; p < nphrases; ++p) {
            ime_session_reset(sess);
            const char* py = kTyping[p];
            std::string pref;
            for (const char* c = py; *c; ++c) {
                char one[2] = { *c, '\0' };
                ime_session_insert(sess, one);
                pref.push_back(*c);
                auto t0 = std::chrono::steady_clock::now();
                (void)ime_session_query(sess, out, 32);
                auto t1 = std::chrono::steady_clock::now();
                double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
                samples.push_back(Sample{ us, pref });
            }
        }
    }

    std::vector<double> vals;
    vals.reserve(samples.size());
    for (const auto& s : samples) vals.push_back(s.us);

    std::vector<Sample> slow = samples;
    std::sort(slow.begin(), slow.end(), [](const Sample& a, const Sample& b) {
        return a.us > b.us;
    });

    std::printf("逐键输入基准: %zu 段 × %d 轮 = %zu 次按键查询\n",
                nphrases, rounds, samples.size());
    std::printf("p50=%.1f us  p90=%.1f us  p95=%.1f us  p99=%.1f us  max=%.1f us\n",
                Percentile(vals, 0.50), Percentile(vals, 0.90),
                Percentile(vals, 0.95), Percentile(vals, 0.99),
                Percentile(vals, 1.00));
    std::printf("最慢按键:\n");
    const size_t top = std::min<size_t>(12, slow.size());
    for (size_t i = 0; i < top; ++i) {
        std::printf("  %8.1f us  %s\n", slow[i].us, slow[i].prefix.c_str());
    }

    ime_session_close(sess);
    ime_close(eng);
    return 0;
}

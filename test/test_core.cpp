/*
 * test_core - 核心引擎命令行测试
 * 用法: test_core <base.fst> <keys.bin> <candidates.bin> [user.txt]
 */
#include "ime_core.h"

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

static void print_candidates(const char* label, ImeEngine* eng,
                             const char* py, int mode, int max_edit) {
    ImeCandidate out[10];
    int n = ime_query(eng, py, mode, max_edit, 10, out);
    std::printf("\n[%s] 拼音='%s' -> %d 条\n", label, py, n);
    for (int i = 0; i < n; ++i) {
        std::printf("  %2d. %-12s w=%.2f %s\n",
                    i + 1, out[i].word, out[i].weight,
                    out[i].is_user ? "[用户]" : "");
    }
}

static void print_phrase(const char* py, ImeEngine* eng) {
    ImeCandidate out[20];
    int n = ime_query_phrase(eng, py, 20, out);
    std::printf("\n[分阶段候选] 拼音='%s' -> %d 条\n", py, n);
    for (int i = 0; i < n; ++i) {
        std::printf("  %2d. %-12s w=%.2f plen=%d\n",
                    i + 1, out[i].word, out[i].weight, out[i].pinyin_len);
    }
}

/* 模拟 TSF 的连续提交：每次取第一个候选，按 pinyin_len 消费剩余拼音 */
static void simulate(const char* py, ImeEngine* eng) {
    std::string rest(py), committed;
    std::printf("\n[连续提交模拟] %s\n", py);
    for (int step = 0; step < 12 && !rest.empty(); ++step) {
        ImeCandidate out[32];
        int n = ime_query_phrase(eng, rest.c_str(), 32, out);
        if (n <= 0) { std::printf("  无候选，剩余=%s\n", rest.c_str()); break; }
        int used = out[0].pinyin_len > 0 ? out[0].pinyin_len : (int)rest.size();
        if (used > (int)rest.size()) used = (int)rest.size();
        std::printf("  第%d次: 剩余=%-16s 选=%-8s plen=%d\n",
                    step + 1, rest.c_str(), out[0].word, used);
        committed += out[0].word;
        rest = rest.substr(used);
    }
    std::printf("  => %s\n", committed.c_str());
}

static std::string read_line(const char* prompt) {
    std::printf("%s", prompt);
    std::string s;
    std::getline(std::cin, s);
    return s;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr,
            "用法: test_core <base.fst> <keys.bin> <candidates.bin> [user.txt]\n");
        return 1;
    }
    const char* user = argc > 4 ? argv[4] : nullptr;
    ImeEngine* eng = ime_open(argv[1], argv[2], argv[3], user);
    if (!eng) {
        std::fprintf(stderr, "打开失败: %s\n", ime_last_error());
        return 1;
    }
    std::printf("引擎加载成功\n");

    print_candidates("前缀", eng, "zhong", IME_QUERY_PREFIX, 0);
    print_candidates("前缀", eng, "zhongwen", IME_QUERY_PREFIX, 0);
    print_candidates("精确", eng, "zhongwen", IME_QUERY_EXACT, 0);
    print_candidates("模糊 d=1", eng, "zhogwen", IME_QUERY_FUZZY, 1);
    print_candidates("模糊 d=1", eng, "xiexie", IME_QUERY_FUZZY, 1);
    print_candidates("模糊 d=2", eng, "zhongguoren", IME_QUERY_FUZZY, 2);

    /* 分阶段候选：同字数词优先 + 追加单字列表 */
    print_phrase("kaifa", eng);
    print_phrase("zhongguo", eng);
    print_phrase("ye", eng);
    print_phrase("youwenti", eng);       /* 无整串完美匹配 → you 的单字 */
    print_phrase("wenti", eng);          /* 二字词 → 问题 */
    print_phrase("went", eng);           /* 拼音未完整，但字数匹配 → 问题/问陶 */
    print_phrase("yiranyouwenti", eng);  /* 前缀 yiran 完美匹配 → 依然 等 */
    simulate("youwenti", eng);
    simulate("yiranyouwenti", eng);
    simulate("zhongguo", eng);
    char syl[32][32];
    int sn = ime_split_syllables("kaifa", syl, 32);
    std::printf("\n[音节切分] kaifa -> %d:", sn);
    for (int i = 0; i < sn; ++i) std::printf(" %s", syl[i]);
    std::printf("\n");

    /* 验证用户词频覆盖 */
    std::printf("\n--- 学习：用户选择 '种' 作为 zhong 的候选 ---\n");
    ime_learn(eng, "zhong", "种", 1.0f);
    ime_learn(eng, "zhong", "种", 1.0f);
    print_candidates("覆盖后", eng, "zhong", IME_QUERY_PREFIX, 0);

    std::printf("\n--- 交互查询（输入空行退出）---\n");
    while (true) {
        std::string py = read_line("拼音> ");
        if (py.empty()) break;
        print_candidates("查询", eng, py.c_str(), IME_QUERY_PREFIX, 0);
    }

    ime_close(eng);
    return 0;
}

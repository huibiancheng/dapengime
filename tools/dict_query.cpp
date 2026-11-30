/*
 * 词典查询小工具（开发用）
 *
 * 用法: dict_query <base.fst> <keys.bin> <candidates.bin> [--abbr|--mix] 拼音 [...]
 * 打印每个拼音键的前 12 个候选，用来快速核对多音字/词组是否进库、排序是否合理。
 *   --abbr  按简拼查（nh → 你好）
 *   --mix   按混排查（fenghl → 风火轮）
 */

#include <cstdio>
#include <cstring>

#include "../../core/include/ime_core.h"

enum QueryKind { Q_EXACT, Q_ABBR, Q_MIX, Q_FUZZY, Q_PREFIX, Q_CORRECT, Q_PHRASE,
                 Q_SENTENCE, Q_SPLIT };

int main(int argc, char** argv) {
    int first = 4;
    QueryKind kind = Q_EXACT;
    if (argc > 4 && std::strcmp(argv[4], "--abbr") == 0) { kind = Q_ABBR; first = 5; }
    if (argc > 4 && std::strcmp(argv[4], "--mix") == 0) { kind = Q_MIX; first = 5; }
    if (argc > 4 && std::strcmp(argv[4], "--fuzzy") == 0) { kind = Q_FUZZY; first = 5; }
    if (argc > 4 && std::strcmp(argv[4], "--prefix") == 0) { kind = Q_PREFIX; first = 5; }
    if (argc > 4 && std::strcmp(argv[4], "--correct") == 0) { kind = Q_CORRECT; first = 5; }
    if (argc > 4 && std::strcmp(argv[4], "--phrase") == 0) { kind = Q_PHRASE; first = 5; }
    if (argc > 4 && std::strcmp(argv[4], "--sentence") == 0) { kind = Q_SENTENCE; first = 5; }
    if (argc > 4 && std::strcmp(argv[4], "--split") == 0) { kind = Q_SPLIT; first = 5; }
    if (argc <= first) {
        std::fprintf(stderr,
            "用法: dict_query <base.fst> <keys.bin> <candidates.bin> "
            "[--abbr|--mix|--fuzzy|--prefix|--correct|--phrase|--sentence] 拼音 [...]\n");
        return 1;
    }
    ImeEngine* eng = ime_open(argv[1], argv[2], argv[3], nullptr);
    if (!eng) {
        std::fprintf(stderr, "打开失败: %s\n", ime_last_error());
        return 1;
    }
    for (int a = first; a < argc; ++a) {
        const char* py = argv[a];
        ImeCandidate out[16];
        if (kind == Q_ABBR) {
            const int n = ime_query_abbrev(eng, py, 12, out);
            std::printf("\n[%s] 简拼 %d 条:", py, n);
            for (int i = 0; i < n; ++i) {
                std::printf(" %s(%d字,%.0f)", out[i].word, out[i].pinyin_len, out[i].weight);
            }
            std::printf("\n");
            continue;
        }
        if (kind == Q_MIX) {
            const int n = ime_query_mix(eng, py, 12, out);
            std::printf("\n[%s] 混拼 %d 条:", py, n);
            for (int i = 0; i < n; ++i) {
                std::printf(" %s(%d字,%.0f)", out[i].word, out[i].pinyin_len, out[i].weight);
            }
            std::printf("\n");
            continue;
        }
        if (kind == Q_SPLIT) {
            /* 音节切分：' 是硬边界，其余最长匹配 */
            char syl[32][32];
            const int n = ime_split_syllables(py, syl, 32);
            std::printf("\n[%s] 音节 %d 个: ", py, n);
            for (int i = 0; i < n; ++i) std::printf("%s%s", i ? "|" : "", syl[i]);
            std::printf("\n");
            continue;
        }
        if (kind == Q_SENTENCE) {
            const int n = ime_query_sentence(eng, py, 3, out);
            std::printf("\n[%s] 整句 %d 条:", py, n);
            for (int i = 0; i < n; ++i) {
                std::printf(" %s(%.2f,consume=%d)", out[i].word, out[i].weight,
                            out[i].pinyin_len);
            }
            std::printf("\n");
            continue;
        }
        if (kind == Q_PHRASE) {
            const int n = ime_query_phrase(eng, py, 16, out);
            std::printf("\n[%s] phrase %d 条:", py, n);
            for (int i = 0; i < n; ++i) {
                std::printf(" %s(%.0f,consume=%d)", out[i].word, out[i].weight,
                            out[i].pinyin_len);
            }
            std::printf("\n");
            continue;
        }
        if (kind == Q_CORRECT) {
            const int n = ime_query_correct(eng, py, 12, out);
            std::printf("\n[%s] 纠正 %d 条:", py, n);
            for (int i = 0; i < n; ++i) {
                std::printf(" %s(%.0f)", out[i].word, out[i].weight);
            }
            std::printf("\n");
            continue;
        }
        if (kind == Q_FUZZY || kind == Q_PREFIX) {
            const int is_fuzzy = (kind == Q_FUZZY) ? 1 : 0;
            const int n = ime_query(eng, py,
                                    is_fuzzy ? IME_QUERY_FUZZY : IME_QUERY_PREFIX,
                                    is_fuzzy ? 3 : 0, 16, out);
            std::printf("\n[%s] %s %d 条:", py, is_fuzzy ? "模糊" : "前缀", n);
            for (int i = 0; i < n; ++i) {
                std::printf(" %s(%.0f)", out[i].word, out[i].weight);
            }
            std::printf("\n");
            continue;
        }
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

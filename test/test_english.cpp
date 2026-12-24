/* test_english.cpp — 英文词库索引（EngIndex）与统一查询集成自检
 *
 * 自包含：用合成的小 eng.bin fixture 验证加载/前缀查询/词频排序/
 * pinyin_len/ensure_fresh 热加载；不依赖真实词典数据。
 * 若 data/eng.bin 存在（本机已构建或 fetch 过），额外做：
 *   1) 真实词库加载 + "the"/"code" 查询抽查；
 *   2) ime_query_unified 端到端：纯英文输入 "code" 应出英文候选。
 * 工作目录约定：仓库根目录（run_tests.* 会先 cd 过去）。
 */
#include "ime_english.h"
#include "ime_core.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(cond)) {                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            ++g_fail;                                                      \
        }                                                                  \
    } while (0)

typedef std::pair<std::string, uint32_t> WordFreq;

/* 写一个合成 eng.bin（词条必须按单词升序，构建器同款格式） */
static bool WriteEngBin(const char* path, const std::vector<WordFreq>& words) {
    std::vector<unsigned char> out;
    const char magic[8] = {'D', 'P', 'E', 'N', 'G', '0', '0', '1'};
    out.insert(out.end(), magic, magic + 8);
    uint32_t n = (uint32_t)words.size();
    out.push_back((unsigned char)(n & 0xFF));
    out.push_back((unsigned char)((n >> 8) & 0xFF));
    out.push_back((unsigned char)((n >> 16) & 0xFF));
    out.push_back((unsigned char)((n >> 24) & 0xFF));
    for (const WordFreq& kv : words) {
        uint16_t len = (uint16_t)kv.first.size();
        out.push_back((unsigned char)(len & 0xFF));
        out.push_back((unsigned char)((len >> 8) & 0xFF));
        out.insert(out.end(), kv.first.begin(), kv.first.end());
        uint32_t f = kv.second;
        out.push_back((unsigned char)(f & 0xFF));
        out.push_back((unsigned char)((f >> 8) & 0xFF));
        out.push_back((unsigned char)((f >> 16) & 0xFF));
        out.push_back((unsigned char)((f >> 24) & 0xFF));
    }
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    size_t w = fwrite(&out[0], 1, out.size(), f);
    fclose(f);
    return w == out.size();
}

static std::vector<WordFreq> FixtureWords() {
    return {
        {"aardvark", 10},
        {"about", 900000},
        {"above", 50000},
        {"an", 800000},
        {"and", 950000},
        {"any", 300000},
        {"cat", 400000},
        {"code", 250000},
        {"codex", 8000},
        {"cold", 120000},
        {"dog", 350000},
    };
}

static void TestFixture(ime::EngIndex* idx, const char* path) {
    CHECK(idx->load(path));
    CHECK(idx->ready());

    /* 前缀 "cod"：code/codex（注意 cold 是 col- 开头，不在 cod 区间） */
    ImeCandidate c[8];
    int n = idx->query("cod", 8, c);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(strcmp(c[0].word, "code") == 0);
        CHECK(strcmp(c[1].word, "codex") == 0);
        /* pinyin_len = min(词长, 输入长=3) */
        CHECK(c[0].pinyin_len == 3);
        CHECK(c[1].pinyin_len == 3);
        /* weight = 10000 + log10(250000)*100 - 30 */
        double expect = 10000.0 + log10(250000.0) * 100.0 - 30.0;
        CHECK(fabs((double)c[0].weight - expect) < 0.01);
        CHECK(c[0].is_user == 0);
    }

    /* 前缀 "co"：code(250000) > cold(120000) > codex(8000)，词频降序；
       pinyin_len = min(词长, 2) 全是 2（选中吃掉已打的两格） */
    n = idx->query("co", 8, c);
    CHECK(n == 3);
    if (n == 3) {
        CHECK(strcmp(c[0].word, "code") == 0);
        CHECK(strcmp(c[1].word, "cold") == 0);
        CHECK(strcmp(c[2].word, "codex") == 0);
        CHECK(c[0].pinyin_len == 2);
        CHECK(c[1].pinyin_len == 2);
        CHECK(c[2].pinyin_len == 2);
    }

    /* 前缀 "an"：and(950000) > an(800000) > any(300000)；
       pinyin_len = min(词长, 输入长=2) 全是 2 */
    n = idx->query("an", 8, c);
    CHECK(n == 3);
    if (n == 3) {
        CHECK(strcmp(c[0].word, "and") == 0);
        CHECK(c[0].pinyin_len == 2);
        CHECK(strcmp(c[1].word, "an") == 0);
        CHECK(c[1].pinyin_len == 2);
        CHECK(strcmp(c[2].word, "any") == 0);
        CHECK(c[2].pinyin_len == 2);
    }

    /* 整词 "code"：code 在前，codex 是前缀扩展；pinyin_len = min(词长, 4) */
    n = idx->query("code", 8, c);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(strcmp(c[0].word, "code") == 0);
        CHECK(c[0].pinyin_len == 4);
        CHECK(strcmp(c[1].word, "codex") == 0);
        CHECK(c[1].pinyin_len == 4);
    }

    /* max_results 截断 */
    n = idx->query("cod", 2, c);
    CHECK(n == 2);

    /* 大写兜底转小写 */
    n = idx->query("COD", 8, c);
    CHECK(n == 2);

    /* 含非字母 / 空 / NULL / 无命中 */
    CHECK(idx->query("co1", 8, c) == 0);
    CHECK(idx->query("", 8, c) == 0);
    CHECK(idx->query(NULL, 8, c) == 0);
    CHECK(idx->query("zzz", 8, c) == 0);
    CHECK(idx->query("cod", 0, c) == 0);
    CHECK(idx->query("cod", 8, NULL) == 0);
}

static void TestMissingAndFresh(const char* path) {
    /* 文件不存在：load 失败、query 恒 0 */
    ime::EngIndex idx;
    CHECK(!idx.load(path));
    CHECK(!idx.ready());
    ImeCandidate c[4];
    CHECK(idx.query("cod", 4, c) == 0);

    /* ensure_fresh：出现 → 载入；变更 → 重载；删除 → 停用 */
    remove(path);
    idx.set_path(path);
    idx.ensure_fresh();
    CHECK(!idx.ready());

    CHECK(WriteEngBin(path, FixtureWords()));
    idx.ensure_fresh();
    CHECK(idx.ready());
    CHECK(idx.query("cod", 4, c) == 2);

    /* 换一份更大的词表（大小变化必被 size 比对抓到） */
    std::vector<WordFreq> v2 = FixtureWords();
    v2.push_back({"zebra", 60000});   /* 重建后仍升序：zebra 在末尾 */
    std::sort(v2.begin(), v2.end(),
              [](const WordFreq& a, const WordFreq& b) { return a.first < b.first; });
    CHECK(WriteEngBin(path, v2));
    idx.ensure_fresh();
    CHECK(idx.ready());
    const int zn = idx.query("zeb", 4, c);
    CHECK(zn == 1);
    if (zn == 1) CHECK(strcmp(c[0].word, "zebra") == 0);

    /* 删除 → 立即停用 */
    remove(path);
    idx.ensure_fresh();
    CHECK(!idx.ready());
    CHECK(idx.query("cod", 4, c) == 0);

    /* 坏 magic → load 拒绝 */
    FILE* f = fopen(path, "wb");
    if (f) {
        const char bad[16] = {'X','X','X','X','X','X','X','X',0,0,0,0,0,0,0,0};
        fwrite(bad, 1, 16, f);
        fclose(f);
    }
    idx.ensure_fresh();   /* 文件在但坏了：重载失败 → 停用，不崩 */
    CHECK(!idx.ready());
    CHECK(idx.query("cod", 4, c) == 0);
    remove(path);
}

/* 真实 data/eng.bin 存在时的抽查 + unified 端到端（CI 无 eng.bin 则跳过） */
static void TestRealData() {
    FILE* probe = fopen("data/eng.bin", "rb");
    if (!probe) {
        printf("      [SKIP] data/eng.bin not present - real-data checks skipped\n");
        return;
    }
    fclose(probe);

    ime::EngIndex idx;
    CHECK(idx.load("data/eng.bin"));
    CHECK(idx.ready());

    ImeCandidate c[8];
    int n = idx.query("the", 8, c);
    CHECK(n > 0);
    if (n > 0) CHECK(strcmp(c[0].word, "the") == 0);   /* the 是 the* 里词频最高的 */

    n = idx.query("code", 8, c);
    CHECK(n > 0);
    if (n > 0) CHECK(strcmp(c[0].word, "code") == 0);

    /* 端到端：unified 对纯英文输入给候选（eng.bin 在 data/ 里必定被发现） */
    remove("build/test_english_user.txt");
    ImeEngine* eng = ime_open("data/base.fst", "data/keys.bin",
                              "data/candidates.bin", "build/test_english_user.txt");
    if (!eng) {
        printf("      [SKIP] ime_open failed - e2e check skipped\n");
        return;
    }
    ImeCandidate u[32];
    int un = ime_query_unified(eng, "code", 32, u);
    bool found_code = false;
    for (int i = 0; i < un; ++i) {
        if (strcmp(u[i].word, "code") == 0) found_code = true;
    }
    CHECK(found_code);   /* 英文候选源已接入 unified（6.5 步） */
    ime_close(eng);
    remove("build/test_english_user.txt");
}

int main() {
    const char* fixture = "build/test_english_eng.bin";
    const char* fresh = "build/test_english_fresh.bin";

    ime::EngIndex idx;
    CHECK(WriteEngBin(fixture, FixtureWords()));
    TestFixture(&idx, fixture);
    remove(fixture);

    TestMissingAndFresh(fresh);

    TestRealData();

    printf("test_english: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
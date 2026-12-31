/* test_pro.cpp — 专业领域词库（ProDicts）与用户词库清空（ime_user_wipe）自检
 *
 * Part A：ProDicts 单元——合成 pro_*.txt fixture 验证 TSV 解析、权重降序、
 *         重复词去重留大、坏行跳过、ensure_fresh 热加载（新文件即时生效）。
 * Part B：引擎集成——用户数据目录放 pro/ fixture，ime_open 后 ime_query 应出
 *         专业词（含启用清单停用/恢复）；再验证 ime_user_wipe 清内存 +
 *         删文件（学习词消失、WAL/快照/bigram 文件都不在）。
 * Part C：启用清单单元——pro/enabled.txt 不存在=全禁用（opt-in）；存在=只加载列出的；
 *         空清单=什么都不加载；清单增删由 ensure_fresh 即时感知。
 * 工作目录约定：仓库根目录（run_tests.* 会先 cd 过去）。
 */
#include "ime_pro.h"
#include "ime_core.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define DPMKDIR(p) _mkdir(p)
#else
#define DPMKDIR(p) mkdir((p), 0755)
#endif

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

static bool WriteFile(const char* path, const char* content) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    const size_t n = strlen(content);
    const size_t w = fwrite(content, 1, n, f);
    fclose(f);
    return w == n;
}

static bool FileExists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static void MkDir(const char* path) {
    DPMKDIR(path);
}

/* ------------------------------------------------------------------ */
/* Part A：ProDicts 单元                                              */
/* ------------------------------------------------------------------ */
static void TestProDictsUnit() {
    const char* base = "build/test_pro_tmp";
    MkDir("build");
    MkDir(base);
    MkDir("build/test_pro_tmp/pro");

    /* 主 fixture：重复词去重留大；坏行（无 tab / 非法键 / 空词）跳过 */
    const char* main_txt =
        "dapengceshi\t大鹏测试\t650.5\n"
        "dapengceshi\t大鹏测试\t600\n"      /* 重复：留 650.5 */
        "yixueyiao\t医学药\t700\n"
        "yixueyiao\t医学药\t700\n"          /* 完全重复：去重 */
        "badline_no_tabs\n"
        "BADKEY\t大写键跳过\t500\n"
        "kongge\t\t500\n"                  /* 空词：跳过 */
        "fuquantui\t权重非数\tabc\n";      /* 权重 0：跳过 */
    CHECK(WriteFile("build/test_pro_tmp/pro/pro_test.txt", main_txt));
    /* opt-in 默认：清单不存在时全禁用，测试要加载词库必须建清单 */
    CHECK(WriteFile("build/test_pro_tmp/pro/enabled.txt", "test\n"));

    ime::ProDicts p;
    p.set_dirs(std::vector<std::string>{base});
    const int n = p.load_all();
    CHECK(n == 2);                          /* 大鹏测试 + 医学药 */
    CHECK(p.ready());
    CHECK(p.entry_count() == 2);

    std::vector<std::pair<std::string, float>> v;
    CHECK(p.Exact("dapengceshi", &v) == 1);
    CHECK(v.size() == 1 && v[0].first == "大鹏测试");
    CHECK(v.size() == 1 && v[0].second > 650.4f && v[0].second < 650.6f);

    CHECK(p.Exact("yixueyiao", &v) == 1);
    CHECK(v.size() == 1 && v[0].first == "医学药");

    CHECK(p.Exact("buduncunzai", &v) == 0);
    CHECK(p.Exact("", &v) == 0);

    /* ensure_fresh：签名没变不重载（ready 保持），新文件出现要能发现。
       opt-in 默认下新文件也要进清单才加载，所以清单同步加 extra。 */
    p.ensure_fresh();
    CHECK(p.ready());
    CHECK(WriteFile("build/test_pro_tmp/pro/pro_extra.txt",
                    "rejiaoci\t热加词\t660\n"));
    CHECK(WriteFile("build/test_pro_tmp/pro/enabled.txt", "test\nextra\n"));
    p.ensure_fresh();
    CHECK(p.Exact("rejiaoci", &v) == 1);
    CHECK(v.size() == 1 && v[0].first == "热加词");

    /* 文件被删：ensure_fresh 后停用 */
    remove("build/test_pro_tmp/pro/pro_test.txt");
    remove("build/test_pro_tmp/pro/pro_extra.txt");
    p.ensure_fresh();
    CHECK(!p.ready());
}

/* ------------------------------------------------------------------ */
/* Part C：启用清单（pro/enabled.txt，设置页勾选框写的就是这份）      */
/* ------------------------------------------------------------------ */
static void TestEnabledList() {
    const char* base = "build/test_pro_en";
    MkDir("build");
    MkDir(base);
    MkDir("build/test_pro_en/pro");
    CHECK(WriteFile("build/test_pro_en/pro/pro_ena.txt",
                    "cenaci\t词A一\t600\n"));
    CHECK(WriteFile("build/test_pro_en/pro/pro_enb.txt",
                    "cenbi\t词B一\t610\n"));

    ime::ProDicts p;
    p.set_dirs(std::vector<std::string>{base});
    p.load_all();

    /* 清单文件不存在：全部禁用（opt-in 默认）——文件在但没加载任何词 */
    CHECK(!p.ready());
    CHECK(!p.IsEnabled("ena"));
    CHECK(!p.IsEnabled("enb"));
    std::vector<std::pair<std::string, float>> v;
    CHECK(p.Exact("cenaci", &v) == 0);
    CHECK(p.Exact("cenbi", &v) == 0);

    /* 只勾选 ena：enb 停用 */
    CHECK(WriteFile("build/test_pro_en/pro/enabled.txt", "ena\n"));
    p.ensure_fresh();
    CHECK(!p.IsEnabled("enb"));
    CHECK(p.IsEnabled("ena"));
    CHECK(p.Exact("cenaci", &v) == 1);
    CHECK(p.Exact("cenbi", &v) == 0);
    CHECK(p.entry_count() == 1);

    /* 两个都勾上：恢复 */
    CHECK(WriteFile("build/test_pro_en/pro/enabled.txt", "ena\nenb\n"));
    p.ensure_fresh();
    CHECK(p.Exact("cenbi", &v) == 1);
    CHECK(p.entry_count() == 2);

    /* 清单删掉：回到全禁用默认（opt-in） */
    remove("build/test_pro_en/pro/enabled.txt");
    p.ensure_fresh();
    CHECK(!p.IsEnabled("enb"));
    CHECK(p.Exact("cenbi", &v) == 0);

    /* 空清单（一个都没勾）：什么都不加载 */
    CHECK(WriteFile("build/test_pro_en/pro/enabled.txt", "\n"));
    p.ensure_fresh();
    CHECK(!p.ready());
    CHECK(p.Exact("cenaci", &v) == 0);

    /* 清理，避免影响后续 */
    remove("build/test_pro_en/pro/enabled.txt");
    remove("build/test_pro_en/pro/pro_ena.txt");
    remove("build/test_pro_en/pro/pro_enb.txt");
}

/* ------------------------------------------------------------------ */
/* Part B：引擎集成（需要 data/ 真实词典）                           */
/* ------------------------------------------------------------------ */
static void TestEngineIntegration() {
    if (!FileExists("data/base.fst")) {
        printf("      [SKIP] data/base.fst 不存在，跳过引擎集成部分\n");
        return;
    }
    MkDir("build");
    MkDir("build/test_pro_engine");
    MkDir("build/test_pro_engine/pro");

    /* 用户目录里的专业词 fixture（模拟设置页下载落盘） */
    CHECK(WriteFile("build/test_pro_engine/pro/pro_engine.txt",
                    "ceshiyongci\t测试用词\t650\n"));
    /* opt-in 默认：清单不存在时全禁用，测试要加载词库必须建清单 */
    CHECK(WriteFile("build/test_pro_engine/pro/enabled.txt", "engine\n"));

    ImeEngine* eng = ime_open("data/base.fst", "data/keys.bin",
                              "data/candidates.bin",
                              "build/test_pro_engine/user.txt");
    CHECK(eng != nullptr);
    if (!eng) return;

    ImeCandidate out[16];
    const int n = ime_query(eng, "ceshiyongci", IME_QUERY_PREFIX,
                            0, 16, out);
    bool found = false;
    for (int i = 0; i < n; ++i) {
        if (strcmp(out[i].word, "测试用词") == 0) {
            found = true;
            /* 文件里的 650 × 运行时加成 1.5（用户勾选了词库就该
               压过普通词典前缀词）= 975 */
            CHECK(out[i].weight > 974.0f && out[i].weight < 976.0f);
            break;
        }
    }
    CHECK(found);

    /* 启用清单：清单存在但没列它 → 查询即停用（ime_query 内部
       ensure_fresh 核对签名，无需重启）；清单列回它恢复启用 */
    CHECK(WriteFile("build/test_pro_engine/pro/enabled.txt", "other\n"));
    {
        const int nx = ime_query(eng, "ceshiyongci", IME_QUERY_PREFIX,
                                 0, 16, out);
        bool gone = true;
        for (int i = 0; i < nx; ++i) {
            if (strcmp(out[i].word, "测试用词") == 0) {
                gone = false;
                break;
            }
        }
        CHECK(gone);
    }
    CHECK(WriteFile("build/test_pro_engine/pro/enabled.txt", "engine\n"));
    {
        const int ny = ime_query(eng, "ceshiyongci", IME_QUERY_PREFIX,
                                 0, 16, out);
        bool back = false;
        for (int i = 0; i < ny; ++i) {
            if (strcmp(out[i].word, "测试用词") == 0) {
                back = true;
                break;
            }
        }
        CHECK(back);
    }

    /* 学习词 → wipe 后消失、文件被删 */
    const char* user_txt = "build/test_pro_engine/user.txt";
    const char* user_dat = "build/test_pro_engine/user.dat";
    const char* bigram_txt = "build/test_pro_engine/bigram.txt";
    /* 先让引擎学一个词不现实（要走 session），直接预置 WAL 再重开 */
    CHECK(WriteFile(user_txt, "jiayici\t甲乙词\t100\n"));
    ime_close(eng);
    eng = ime_open("data/base.fst", "data/keys.bin", "data/candidates.bin",
                   user_txt);
    CHECK(eng != nullptr);
    if (!eng) return;

    const int n2 = ime_query(eng, "jiayici", IME_QUERY_PREFIX, 0, 16, out);
    bool learned = false;
    for (int i = 0; i < n2; ++i) {
        if (strcmp(out[i].word, "甲乙词") == 0 && out[i].is_user == 1) {
            learned = true;
            break;
        }
    }
    CHECK(learned);
    /* 学习会触发快照/WAL 落盘，bigram 也可能被写出来 */
    CHECK(FileExists(user_txt));

    ime_user_wipe(eng);
    /* 用户词 WAL/快照、bigram 都要清掉。注意 user.txt 会被 wipe 里的
       重开逻辑重新创建成空文件，所以断言"不存在或为空" */
    CHECK(!FileExists(user_dat));
    CHECK(!FileExists(bigram_txt));
    if (FileExists(user_txt)) {
        struct stat st;
        stat(user_txt, &st);
        CHECK(st.st_size == 0);
    }

    const int n3 = ime_query(eng, "jiayici", IME_QUERY_PREFIX, 0, 16, out);
    bool still = false;
    for (int i = 0; i < n3; ++i) {
        if (strcmp(out[i].word, "甲乙词") == 0 && out[i].is_user == 1) {
            still = true;
            break;
        }
    }
    CHECK(!still);                          /* 内存里的用户词已清空 */

    /* wipe 后同一引擎实例继续学习要能正常落盘（验证 Open 重入后
       日志流没坏——以前二次 Open 不关旧流，新写入会落到已删文件） */
    ime_learn(eng, "bingyicisi", "丙乙词四", 1.0f);
    ime_close(eng);
    eng = ime_open("data/base.fst", "data/keys.bin", "data/candidates.bin",
                   user_txt);
    CHECK(eng != nullptr);
    if (eng) {
        const int n5 = ime_query(eng, "bingyicisi", IME_QUERY_PREFIX, 0, 16, out);
        bool ok = false;
        for (int i = 0; i < n5; ++i) {
            if (strcmp(out[i].word, "丙乙词四") == 0 && out[i].is_user == 1) {
                ok = true;
                break;
            }
        }
        CHECK(ok);
        ime_close(eng);
    }
}

int main() {
    TestProDictsUnit();
    TestEnabledList();
    TestEngineIntegration();
    printf("test_pro: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
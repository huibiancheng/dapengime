/* test_english.cpp — 英文词库索引（EngIndex）与统一查询集成自检
 *
 * 自包含：用合成的小 eng.bin fixture 验证加载/前缀查询/词频排序/
 * pinyin_len/ensure_fresh 热加载；不依赖真实词典数据。
 * 若 data/eng.bin 存在（本机已构建或 fetch 过），额外做：
 *   1) 真实词库加载 + "the"/"code" 查询抽查；
 *   2) ime_query_unified 端到端：纯英文输入 "code" 应出英文候选；
 *   3) 中英混排候选："ai"/"emo" 中英同屏，纯英文排在全部中文之后；
 *   4) 会话级混输：选中文→打英文→回车原样上屏（吗code）；选英文候选
 *      只上屏不学词（pinyin_len 负号、sentence_learn=0、用户词库不落盘）。
 * 工作目录约定：仓库根目录（run_tests.* 会先 cd 过去）。
 */
#include "ime_english.h"
#include "ime_core.h"
#include "ime_session.h"
#include "ime_build.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/stat.h>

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

static bool HasHan(const char* w) {
    for (const unsigned char* p = (const unsigned char*)w; *p; ++p)
        if (*p >= 0x80) return true;
    return false;
}

/* 中英混排同屏候选："ai"/"emo" 既是合法拼音（中文候选必然存在），又是
   eng_curated 精选词（eng.bin 里必定有）。
   - "ai" 单音节：不触发 6.4 置顶，英文排中文之后（中文优先）；
   - "emo" 多音节（e+mo）：触发 6.4 置顶，英文排最前，恶魔 等中文
     候选仍在（被挤到后面，不丢）。 */
static void TestMixedCandidates(ImeEngine* eng) {
    ImeCandidate u[64];

    int n = ime_query_unified(eng, "ai", 64, u);
    int zh = 0, en = 0;
    for (int i = 0; i < n; ++i) {
        if (HasHan(u[i].word)) ++zh; else ++en;
    }
    CHECK(n > 0 && zh >= 5 && en >= 1);   /* 爱… 与英文候选同屏共存 */

    n = ime_query_unified(eng, "emo", 64, u);
    bool found_emo = false;
    int first_en = -1, last_zh = -1;
    for (int i = 0; i < n; ++i) {
        if (strcmp(u[i].word, "emo") == 0) found_emo = true;
        if (HasHan(u[i].word)) last_zh = i;
        else if (first_en < 0) first_en = i;
    }
    CHECK(found_emo);            /* 精选词 "emo" 必在词库里（6 条 < 12 上限，无截断） */
    CHECK(last_zh >= 0);         /* 恶魔 等中文候选仍在（置顶后被挤到后面） */
    CHECK(first_en == 0);        /* 多音节拼音精确命中 → 6.4 置顶第一 */
}

/* 会话级中英混输：① 选中文→再打英文→回车原样上屏（吗code）；
   ② 选英文候选正确上屏并消耗字母，但不学词（会话层负号标记）。 */
static void TestSessionMixed() {
    const char* user = "build/test_english_mixed_user.txt";
    remove(user);
    remove("build/test_english_mixed_user.dat");
    ImeEngine* eng = ime_open("data/base.fst", "data/keys.bin",
                              "data/candidates.bin", user);
    if (!eng) {
        printf("      [SKIP] ime_open failed - session mixed checks skipped\n");
        return;
    }
    ImeSession* s = ime_session_create(eng);
    CHECK(s != nullptr);
    if (!s) { ime_close(eng); return; }

    /* ① ma → 选「吗」→ 打 code → 回车原样上屏 */
    ime_session_insert(s, "ma");
    ImeCandidate c[64];
    int n = ime_session_query(s, c, 64);
    int idx = -1;
    for (int i = 0; i < n; ++i) {
        if (strcmp(c[i].word, "吗") == 0) { idx = i; break; }
    }
    CHECK(idx >= 0);
    if (idx >= 0) {
        ImeSessionResult r;
        memset(&r, 0, sizeof(r));
        CHECK(ime_session_select(s, idx, &r) == 1);
        CHECK(r.kind == IME_SEL_COMMITTED);
        CHECK(strcmp(r.text, "吗") == 0);
        CHECK(r.consumed == 2);
        ime_session_insert(s, "code");
        CHECK(strcmp(ime_session_pinyin(s), "code") == 0);
        memset(&r, 0, sizeof(r));
        CHECK(ime_session_commit_raw(s, &r) == 1);
        CHECK(r.kind == IME_SEL_COMMITTED);
        CHECK(strcmp(r.text, "code") == 0);
        CHECK(ime_session_empty(s) != 0);
    }

    /* ② 选英文候选：code 上屏、消耗 4 个字母；不学词、不误判整句 */
    ime_session_reset(s);
    ime_session_insert(s, "code");
    n = ime_session_query(s, c, 64);
    int ei = -1;
    for (int i = 0; i < n; ++i) {
        if (strcmp(c[i].word, "code") == 0) { ei = i; break; }
    }
    CHECK(ei >= 0);
    if (ei >= 0) {
        CHECK(c[ei].pinyin_len == -4);   /* 负号 = 只上屏不学词，消耗保留 */
        ImeSessionResult r;
        memset(&r, 0, sizeof(r));
        CHECK(ime_session_select(s, ei, &r) == 1);
        CHECK(r.kind == IME_SEL_COMMITTED);
        CHECK(strcmp(r.text, "code") == 0);
        CHECK(r.consumed == 4);
        CHECK(r.sentence_learn == 0);    /* 不再被误判成整句简拼 */
        CHECK(ime_session_empty(s) != 0);
    }

    ime_session_close(s);
    ime_close(eng);

    /* 用户词库里没有落下任何英文（「吗」是中文词，学进去没问题） */
    FILE* f = fopen(user, "rb");
    if (f) {
        char buf[4096];
        std::string all;
        size_t got;
        while ((got = fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, got);
        fclose(f);
        CHECK(all.find("code") == std::string::npos);
    }
    remove(user);
    remove("build/test_english_mixed_user.dat");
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

    /* 英文候选不占「中文补齐」名额：github 命中约 9 条中文声母候选
       + 英文候选，旧版 merged.size()=10 会把编辑距离模糊补齐整个
       禁掉；修复后中文候选应补满到 10 条（门槛和补齐上限都只数中文）。 */
    {
        ImeCandidate g[32];
        int gn = ime_query_unified(eng, "github", 32, g);
        int cjk = 0;
        bool has_ascii = false;
        bool eng_marked = true;
        for (int i = 0; i < gn; ++i) {
            bool han = false;
            bool pure_en = true;
            for (const unsigned char* p = (const unsigned char*)g[i].word; *p; ++p) {
                if (*p >= 0x80) { han = true; break; }
                if (*p < 'a' || *p > 'z') pure_en = false;
            }
            if (han) {
                ++cjk;
            } else {
                has_ascii = true;
                /* 纯 a-z 词条必须在源头带负 plen（只上屏不学词），
                   直调宿主据此跳过学词 */
                if (pure_en && g[i].pinyin_len >= 0) eng_marked = false;
            }
        }
        CHECK(has_ascii);   /* 英文候选源确实在 github 上参与 */
        CHECK(cjk >= 10);   /* 中文模糊补齐名额不再被英文顶掉 */
        CHECK(eng_marked);  /* 纯英文候选源头打负号 */
    }

    /* 6.4 早期置顶：code 不是合法拼音切分、英文词库又收录整串 →
       英文候选直接排第一，不再被纠正/模糊凑出的中文挤到后面
       （bug 实测旧版 64 个名额全被中文占满，一个英文都看不到）。 */
    {
        ImeCandidate c2[32];
        const int cn = ime_query_unified(eng, "code", 32, c2);
        CHECK(cn > 0);
        if (cn > 0) CHECK(strcmp(c2[0].word, "code") == 0);
    }

    /* 启用清单也管英文词库：清单存在且没列 english → 英文候选停用；
       删掉清单回到全禁用默认（opt-in）。（XDG_DATA_HOME 已隔离，写的是测试目录） */
    {
        const char* pro_dir = "build/test_english_xdg/dapengime/pro";
        mkdir("build/test_english_xdg/dapengime", 0755);
        mkdir(pro_dir, 0755);
        const char* en_list = "build/test_english_xdg/dapengime/pro/enabled.txt";
        FILE* f = fopen(en_list, "wb");
        CHECK(f != nullptr);
        if (f) { fputs("some_other_dict\n", f); fclose(f); }

        ImeCandidate g2[32];
        const int gn2 = ime_query_unified(eng, "code", 32, g2);
        bool has_eng = false;
        for (int i = 0; i < gn2; ++i) {
            bool han = false;
            for (const unsigned char* p = (const unsigned char*)g2[i].word;
                 *p; ++p) {
                if (*p >= 0x80) { han = true; break; }
            }
            if (!han) { has_eng = true; break; }
        }
        CHECK(!has_eng);   /* 清单没列 english：英文候选停用 */

        remove(en_list);
        const int gn3 = ime_query_unified(eng, "code", 32, g2);
        /* 清单删掉：全禁用默认，英文候选不再置顶 */
        bool has_eng2 = false;
        for (int i = 0; i < gn3; ++i) {
            bool han = false;
            for (const unsigned char* p = (const unsigned char*)g2[i].word;
                 *p; ++p) {
                if (*p >= 0x80) { han = true; break; }
            }
            if (!han) { has_eng2 = true; break; }
        }
        CHECK(!has_eng2);
    }

    /* TestMixedCandidates 要 english 启用（6.4 置顶 + 6.5 英文候选），
       上面的门控测试把清单删了，这里重建只列 english 的清单。 */
    {
        const char* en_list = "build/test_english_xdg/dapengime/pro/enabled.txt";
        FILE* f = fopen(en_list, "wb");
        CHECK(f != nullptr);
        if (f) { fputs("english\n", f); fclose(f); }
    }

    TestMixedCandidates(eng);
    ime_close(eng);
    remove("build/test_english_user.txt");
}

/* 直调 ime_learn / ime_learn_abbrev_sentence 的宿主不经过 ImeSession
   选词层（JNI DoQuery/DoLearn、各平台外壳）：学词入口本身必须拒收
   纯英文词（英文只上屏不学词）；中文词照常入库。 */
static void TestDirectLearnGate() {
    const char* user = "build/test_english_direct_user.txt";
    remove(user);
    remove("build/test_english_direct_user.dat");
    ImeEngine* eng = ime_open("data/base.fst", "data/keys.bin",
                              "data/candidates.bin", user);
    if (!eng) {
        printf("      [SKIP] ime_open failed - direct-learn gate skipped\n");
        return;
    }
    ime_learn(eng, "code", "code", 1.0f);
    ime_learn(eng, "github", "github", 1.0f);
    ime_learn(eng, "kd", "看到", 1.0f);
    ime_learn_abbrev_sentence(eng, "kd", "看到", 1.0f);
    ime_close(eng);

    std::string all;
    FILE* f = fopen(user, "rb");
    if (f) {
        char buf[4096];
        size_t got;
        while ((got = fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, got);
        fclose(f);
    }
    CHECK(all.find("code") == std::string::npos);
    CHECK(all.find("github") == std::string::npos);
    CHECK(all.find("看到") != std::string::npos);
    remove(user);
    remove("build/test_english_direct_user.dat");
}

/* 6.4 置顶规则 fixture 测试（不依赖 data/eng.bin，CI 也跑）：
   用户目录放一份 fixture eng.bin（code/meeting/tan 整串收录），验证：
   - 多音节拼音 meeting（mei+ting）→ 置顶（实测旧版排 #11 被挤到第二页）；
   - 单音节 tan → 不置顶，中文优先（打 tan 要的是 谈/弹 这类字）；
   - 非拼音 code → 置顶（回归守卫）。 */
static void TestPinRules() {
    FILE* probe = fopen("data/base.fst", "rb");
    if (!probe) {
        printf("      [SKIP] data/base.fst not present - pin rule checks skipped\n");
        return;
    }
    fclose(probe);

    mkdir("build", 0755);
    mkdir("build/test_english_engpin", 0755);
    /* 清掉上次残留（含配置目录的 enabled.txt，避免门控测试留下的
       「english 停用」清单干扰置顶断言） */
    remove("build/test_english_engpin/eng.bin");
    remove("build/test_english_engpin/user.txt");
    remove("build/test_english_xdg/dapengime/pro/enabled.txt");
    /* opt-in 默认：清单不存在时全禁用。置顶断言要 english 启用，
       重建只列 english 的清单（TestPinRules 内部用完不删，
       后续 TestMixedEnglishSentences 也依赖它）。 */
    mkdir("build/test_english_xdg/dapengime", 0755);
    mkdir("build/test_english_xdg/dapengime/pro", 0755);
    {
        FILE* f = fopen("build/test_english_xdg/dapengime/pro/enabled.txt", "wb");
        if (f) { fputs("english\n", f); fclose(f); }
    }

    /* fixture 词表按单词升序：code < meeting < tan */
    const std::vector<WordFreq> pin_words = {
        {"code", 800000}, {"meeting", 300000}, {"tan", 50000},
    };
    CHECK(WriteEngBin("build/test_english_engpin/eng.bin", pin_words));

    ImeEngine* eng = ime_open("data/base.fst", "data/keys.bin",
                              "data/candidates.bin",
                              "build/test_english_engpin/user.txt");
    if (!eng) {
        printf("      [SKIP] ime_open failed - pin rule checks skipped\n");
        return;
    }

    ImeCandidate c[32];
    /* 多音节拼音：meeting 精确命中 → 置顶 */
    const int n1 = ime_query_unified(eng, "meeting", 32, c);
    CHECK(n1 > 0);
    if (n1 > 0) CHECK(strcmp(c[0].word, "meeting") == 0);

    /* 单音节：tan 精确命中也不置顶，中文在前 */
    const int n2 = ime_query_unified(eng, "tan", 32, c);
    CHECK(n2 > 0);
    if (n2 > 0) CHECK(strcmp(c[0].word, "tan") != 0);

    /* 非拼音：code 置顶（回归守卫） */
    const int n3 = ime_query_unified(eng, "code", 32, c);
    CHECK(n3 > 0);
    if (n3 > 0) CHECK(strcmp(c[0].word, "code") == 0);

    ime_close(eng);
    remove("build/test_english_engpin/eng.bin");
    remove("build/test_english_engpin/user.txt");
}

/* 整句嵌英文：拼音+英文混输串直接出「中文+英文+中文」拼接候选
   （英文词在句首/句中/句尾都行）；eng.bin 里 an/in 这类短英文词不
   在拼音串里乱匹配（长度 <4 门槛）。data/eng.bin 缺失时跳过。 */
static void TestMixedEnglishSentences() {
    FILE* probe = fopen("data/eng.bin", "rb");
    if (!probe) {
        printf("      [SKIP] data/eng.bin not present - mixed-english checks skipped\n");
        return;
    }
    fclose(probe);

    const char* user = "build/test_english_mixeng_user.txt";
    remove(user);
    ImeEngine* eng = ime_open("data/base.fst", "data/keys.bin",
                              "data/candidates.bin", user);
    if (!eng) {
        printf("      [SKIP] ime_open failed - mixed-english checks skipped\n");
        return;
    }

    ImeCandidate u[32];
    /* 1) 句尾嵌：wohenxihuanmeeting → 我很欢meeting */
    const int n1 = ime_query_unified(eng, "wohenxihuanmeeting", 32, u);
    bool found_end = false;
    for (int i = 0; i < n1; ++i) {
        if (strstr(u[i].word, "meeting") != nullptr && HasHan(u[i].word)) {
            found_end = true;
            CHECK(u[i].pinyin_len < 0);   /* 混排候选不学词、吃整串 */
            break;
        }
    }
    CHECK(found_end);

    /* 2) 句首嵌：meetinghenhao → meeting很好 */
    const int n2 = ime_query_unified(eng, "meetinghenhao", 32, u);
    bool found_start = false;
    for (int i = 0; i < n2; ++i) {
        if (strstr(u[i].word, "meeting") != nullptr && HasHan(u[i].word)) {
            found_start = true;
            break;
        }
    }
    CHECK(found_start);

    /* 3) 句中嵌：womenmeetinghenmang → 我们meeting很忙 */
    const int n3 = ime_query_unified(eng, "womenmeetinghenmang", 32, u);
    bool found_mid = false;
    for (int i = 0; i < n3; ++i) {
        if (strstr(u[i].word, "meeting") != nullptr && HasHan(u[i].word)) {
            found_mid = true;
            break;
        }
    }
    CHECK(found_mid);

    /* 4) 短词守卫：pingan（平安）里含 an（eng.bin 收录），长度 <4
       不该匹配；整串不出任何英文候选 */
    const int n4 = ime_query_unified(eng, "pingan", 32, u);
    bool has_ascii = false;
    for (int i = 0; i < n4; ++i) {
        if (!HasHan(u[i].word)) has_ascii = true;
    }
    CHECK(!has_ascii);

    /* 5) 混排明显优于中文整句时置顶：meetinghenhao 的中文整句是硬凑垃圾
       （PMI 负），混排「meeting很好」应排第一，不被垃圾句压到后面 */
    const int n5 = ime_query_unified(eng, "meetinghenhao", 32, u);
#if DAPENGIME_HAVE_NGRAM
    CHECK(n5 > 0 && strstr(u[0].word, "meeting") != nullptr &&
          HasHan(u[0].word));
#else
    /* lite 构建没有词级搭配表，混排 vs 整句的仲裁分数不完整：
       只验证混排候选确实产出，不校验它一定置顶。 */
    CHECK(n5 > 0);
    bool found_mix = false;
    for (int i = 0; i < n5; ++i) {
        if (strstr(u[i].word, "meeting") != nullptr && HasHan(u[i].word)) {
            found_mix = true;
            break;
        }
    }
    CHECK(found_mix);
#endif

    /* 6) 中文整句可信时混排不抢位：womenhenmang 的「我们很忙」是正常整句，
       应排第一；混排「women很忙」只是英文词巧合，不能顶掉它 */
    const int n6 = ime_query_unified(eng, "womenhenmang", 32, u);
    CHECK(n6 > 0 && strcmp(u[0].word, "我们很忙") == 0);

    ime_close(eng);
    remove(user);
}

int main() {
    const char* fixture = "build/test_english_eng.bin";
    const char* fresh = "build/test_english_fresh.bin";

    /* 配置目录隔离：XDG_DATA_HOME 指到测试目录，引擎的启用清单/配置
       就不会读到开发者机器上的真实数据（~/.local/share/dapengime 等）。 */
    mkdir("build", 0755);
    mkdir("build/test_english_xdg", 0755);
    setenv("XDG_DATA_HOME", "build/test_english_xdg", 1);
    /* opt-in 默认：清单不存在时全禁用。建清单列出 english，
       让英文候选/混排测试有词库可用（各测试函数内部按需删/写清单）。 */
    mkdir("build/test_english_xdg/dapengime", 0755);
    mkdir("build/test_english_xdg/dapengime/pro", 0755);
    {
        FILE* f = fopen("build/test_english_xdg/dapengime/pro/enabled.txt", "wb");
        if (f) { fputs("english\n", f); fclose(f); }
    }

    ime::EngIndex idx;
    CHECK(WriteEngBin(fixture, FixtureWords()));
    TestFixture(&idx, fixture);
    remove(fixture);

    TestMissingAndFresh(fresh);

    TestRealData();
    TestPinRules();
    TestMixedEnglishSentences();
    TestSessionMixed();
    TestDirectLearnGate();

    printf("test_english: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
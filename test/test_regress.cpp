/*
 * test_regress —— 回归测试：把真实使用中踩过的坑固化成断言
 *
 * 用法:
 *   test_regress <data_dir> [--verbose] [--user <dir>]
 *
 *   data_dir 需要包含 base.fst / keys.bin / candidates.bin / abbrev.bin。
 *   用户词库放在临时目录（默认 %TEMP%/dapeng_test_regress，Linux 用
 *   $TMPDIR），每次运行前清空——不碰真实词库。
 *
 * 每条用例对应一次真实反馈，注释里写了当时的症状。改坏了哪一条会直接
 * 报出来，而不是等用户打出来才发现。
 *
 * 退出码: 0 = 全部通过, 1 = 有失败
 */
#include "ime_core.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#  include <windows.h>
#  include <direct.h>
#  define MAKE_DIR(p) _mkdir(p)
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#  define MAKE_DIR(p) mkdir((p), 0755)
#endif

/* ------------------------------------------------------------------ */
/* 断言框架                                                            */
/* ------------------------------------------------------------------ */

static int g_pass = 0;
static int g_fail = 0;
static bool g_verbose = false;

static void Section(const char* title) {
    std::printf("\n== %s ==\n", title);
}

static void Check(bool ok, const std::string& name, const std::string& detail = "") {
    if (ok) {
        ++g_pass;
        if (g_verbose) std::printf("  ok   %s\n", name.c_str());
    } else {
        ++g_fail;
        if (detail.empty()) std::printf("  FAIL %s\n", name.c_str());
        else std::printf("  FAIL %s  (%s)\n", name.c_str(), detail.c_str());
    }
}

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

static int CountChars(const char* s) {
    int n = 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        if ((*p & 0xC0) != 0x80) ++n;
    }
    return n;
}

static std::string ReadAll(const std::string& path) {
    std::ifstream f(path.c_str(), std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static bool FileHasLine(const std::string& path, const std::string& needle) {
    return ReadAll(path).find(needle) != std::string::npos;
}

static std::string Join(const std::vector<std::string>& v) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) s += "|";
        s += v[i];
    }
    return s;
}

static std::string TempDir() {
#ifdef _WIN32
    const char* t = std::getenv("TEMP");
    if (!t) t = std::getenv("TMP");
    std::string d = t ? std::string(t) : std::string(".");
#else
    const char* t = std::getenv("TMPDIR");
    std::string d = t ? std::string(t) : std::string("/tmp");
#endif
    d += "/dapeng_test_regress";
    MAKE_DIR(d.c_str());
    return d;
}

/* ------------------------------------------------------------------ */
/* 引擎包装                                                            */
/* ------------------------------------------------------------------ */

struct Eng {
    ImeEngine* e = nullptr;
    Eng(const std::string& data, const std::string& user) {
        e = ime_open((data + "/base.fst").c_str(),
                     (data + "/keys.bin").c_str(),
                     (data + "/candidates.bin").c_str(),
                     user.empty() ? nullptr : user.c_str());
        if (!e) std::printf("  [warn] ime_open 失败: %s\n", ime_last_error());
    }
    ~Eng() { if (e) ime_close(e); }
    bool ok() const { return e != nullptr; }
};

static std::vector<ImeCandidate> Phrase(ImeEngine* e, const char* py, int max = 32) {
    std::vector<ImeCandidate> v((size_t)max);
    int n = ime_query_phrase(e, py, max, v.data());
    v.resize(n > 0 ? (size_t)n : 0);
    return v;
}

static std::vector<ImeCandidate> Sentence(ImeEngine* e, const char* py, int max = 4) {
    std::vector<ImeCandidate> v((size_t)max);
    int n = ime_query_sentence(e, py, max, v.data());
    v.resize(n > 0 ? (size_t)n : 0);
    return v;
}

/* 找词，返回下标；-1 = 没有 */
static int Find(const std::vector<ImeCandidate>& v, const char* word) {
    for (size_t i = 0; i < v.size(); ++i) {
        if (std::strcmp(v[i].word, word) == 0) return (int)i;
    }
    return -1;
}

static std::string First(const std::vector<ImeCandidate>& v) {
    return v.empty() ? std::string("<空>") : std::string(v[0].word);
}

static std::string Dump(const std::vector<ImeCandidate>& v, size_t n = 8) {
    std::string s;
    for (size_t i = 0; i < v.size() && i < n; ++i) {
        if (i) s += " ";
        s += v[i].word;
        s += "(";
        s += std::to_string(v[i].pinyin_len);
        s += ")";
    }
    return s;
}

/* ------------------------------------------------------------------ */
/* 1. 音节切分                                                         */
/* ------------------------------------------------------------------ */

static void TestSyllables() {
    Section("音节切分（' 是硬边界，其余最长匹配）");

    struct Case { const char* py; const char* want; const char* note; };
    const Case cases[] = {
        {"xian",          "xian",             "整串是合法音节就不拆"},
        {"xi'an",         "xi|an",            "' 强制切成两个"},
        {"qie",           "qie",              "用户反馈的原例"},
        {"qi'e",          "qi|e",             "' 才切成企鹅"},
        {"fangan",        "fang|an",          "无 ' 时最长匹配"},
        {"fenghuangling", "feng|huang|ling",  "常规三音节"},
    };
    for (const auto& c : cases) {
        char buf[16][32];
        const int n = ime_split_syllables(c.py, buf, 16);
        std::vector<std::string> got;
        for (int i = 0; i < n; ++i) got.push_back(buf[i]);
        Check(Join(got) == c.want,
              std::string("split ") + c.py + " = " + c.want,
              "实际=" + Join(got) + "，" + c.note);
    }
}

/* ------------------------------------------------------------------ */
/* 2. 一个合法音节不许硬拆成两个                                       */
/* ------------------------------------------------------------------ */

static void TestSingleSyllable(ImeEngine* e) {
    Section("单音节不硬拆（xin 报的 bug：xian 不该出西安）");

    {
        auto v = Phrase(e, "xian");
        Check(First(v) == "先", "phrase xian 首位=先", "首位=" + First(v));
        Check(Find(v, "西安") < 0, "phrase xian 不含 西安", Dump(v));
    }
    {
        auto v = Phrase(e, "xi'an");
        Check(Find(v, "西安") >= 0, "phrase xi'an 含 西安", Dump(v));
        Check(First(v) == "西岸", "phrase xi'an 首位=西岸", "首位=" + First(v));
    }
    {
        auto v = Phrase(e, "qie");
        Check(Find(v, "企鹅") < 0, "phrase qie 不含 企鹅", Dump(v));
    }
    {
        auto v = Phrase(e, "qi'e");
        Check(First(v) == "企鹅", "phrase qi'e 首位=企鹅", "首位=" + First(v));
    }
}

/* ------------------------------------------------------------------ */
/* 3. 词组候选层次：长段 → 短段 → 单字                                 */
/* ------------------------------------------------------------------ */

static void TestPhraseOrder(ImeEngine* e) {
    Section("词组候选层次（lajixiang 只出单字、漏掉「垃圾」）");
    {
        auto v = Phrase(e, "nihao");
        Check(First(v) == "你好", "phrase nihao 首位=你好", "首位=" + First(v));
    }
    {
        /* 用户原话：打 lajixiang，三个字的词之后应该先出「垃圾」再出单字 */
        auto v = Phrase(e, "lajixiang");
        const int i3 = Find(v, "垃圾箱");
        const int i2 = Find(v, "垃圾");
        const int i1 = Find(v, "啦");
        Check(First(v) == "垃圾箱", "phrase lajixiang 首位=垃圾箱", "首位=" + First(v));
        Check(i2 >= 0, "phrase lajixiang 含 垃圾", Dump(v));
        if (i2 >= 0) {
            Check(v[(size_t)i2].pinyin_len == 4,
                  "phrase lajixiang 垃圾 consume=4",
                  "plen=" + std::to_string(v[(size_t)i2].pinyin_len));
        }
        Check(i2 >= 0 && i1 >= 0 && i2 < i1,
              "phrase lajixiang 垃圾 排在单字之前",
              Dump(v));
        Check(i3 >= 0, "phrase lajixiang 含 垃圾箱", Dump(v));
    }
    {
        auto v = Phrase(e, "bukaixin");
        const int i2 = Find(v, "不开");
        const int i1 = Find(v, "不");
        Check(First(v) == "不开心", "phrase bukaixin 首位=不开心", "首位=" + First(v));
        Check(i2 >= 0 && i1 >= 0 && i2 < i1, "phrase bukaixin 不开 在不 之前", Dump(v));
    }
    {
        auto v = Phrase(e, "zhongguoren");
        const int i2 = Find(v, "中国");
        const int i1 = Find(v, "中");
        Check(First(v) == "中国人", "phrase zhongguoren 首位=中国人", "首位=" + First(v));
        Check(i2 >= 0 && i1 >= 0 && i2 < i1, "phrase zhongguoren 中国 在中 之前", Dump(v));
    }
    {
        auto v = Phrase(e, "shurufa");
        const int i2 = Find(v, "输入");
        const int i1 = Find(v, "输");
        Check(First(v) == "输入法", "phrase shurufa 首位=输入法", "首位=" + First(v));
        Check(i2 >= 0 && i1 >= 0 && i2 < i1, "phrase shurufa 输入 在输 之前", Dump(v));
    }
    {
        auto v = Phrase(e, "youwenti");
        Check(First(v) == "有问题", "phrase youwenti 首位=有问题", "首位=" + First(v));
    }
    {
        /* 前缀扩展词：开放的真拼音是 kaifang，打 kaifa 选它不该被学成 kaifa→开放 */
        auto v = Phrase(e, "kaifa");
        const int i = Find(v, "开放");
        Check(First(v) == "开发", "phrase kaifa 首位=开发", "首位=" + First(v));
        Check(i >= 0, "phrase kaifa 含 开放", Dump(v));
        if (i >= 0) {
            Check(v[(size_t)i].pinyin_len < 0,
                  "phrase kaifa 开放 pinyin_len<0（不可学词）",
                  "plen=" + std::to_string(v[(size_t)i].pinyin_len));
        }
    }
}

/* ------------------------------------------------------------------ */
/* 4. 拼错纠正                                                         */
/* ------------------------------------------------------------------ */

static void TestCorrect(ImeEngine* e) {
    Section("拼错纠正（fenghangling → 凤凰岭）");

    {
        auto v = Phrase(e, "fenghangling");
        const int i = Find(v, "凤凰岭");
        Check(i == 0, "phrase fenghangling 首位=凤凰岭", Dump(v));
        if (i >= 0) {
            Check(v[(size_t)i].pinyin_len < 0,
                  "纠正词 pinyin_len<0（不学词）",
                  "plen=" + std::to_string(v[(size_t)i].pinyin_len));
        }
    }
    {
        /* 末尾 l 能长成 ling，判定"还在打字"，不该把人名顶上来 */
        auto v = Phrase(e, "fenghangl");
        Check(Find(v, "凤凰岭") < 0, "phrase fenghangl 不纠正", Dump(v));
        Check(First(v) == "封航", "phrase fenghangl 首位=封航", "首位=" + First(v));
    }
    {
        /* 末尾 jng 长不成任何音节，才是真打错 */
        auto v = Phrase(e, "beijng");
        Check(First(v) == "北京", "phrase beijng 首位=北京", "首位=" + First(v));
    }
    {
        auto v = Sentence(e, "fenghangl");
        Check(v.empty(), "sentence fenghangl = 0（半音节不组句）",
              "条数=" + std::to_string(v.size()));
    }
}

/* ------------------------------------------------------------------ */
/* 5. 简拼 / 混拼                                                      */
/* ------------------------------------------------------------------ */

static void TestAbbrevMix(ImeEngine* e) {
    Section("简拼 / 混拼");

    {
        ImeCandidate buf[12];
        const int n = ime_query_abbrev(e, "nh", 12, buf);
        std::vector<ImeCandidate> v(buf, buf + (n > 0 ? n : 0));
        Check(Find(v, "你好") >= 0, "abbrev nh 含 你好", Dump(v));
    }
    {
        ImeCandidate buf[12];
        const int n = ime_query_mix(e, "fenghl", 12, buf);
        std::vector<ImeCandidate> v(buf, buf + (n > 0 ? n : 0));
        Check(Find(v, "风火轮") >= 0, "mix fenghl 含 风火轮", Dump(v));
    }
    {
        ImeCandidate buf[12];
        const int n = ime_query_mix(e, "zhongguor", 12, buf);
        std::vector<ImeCandidate> v(buf, buf + (n > 0 ? n : 0));
        Check(Find(v, "中国人") >= 0, "mix zhongguor 含 中国人", Dump(v));
    }
}

/* ------------------------------------------------------------------ */
/* 6. 整句组句                                                         */
/* ------------------------------------------------------------------ */

static void TestSentence(ImeEngine* e) {
    Section("整句组句");

    struct Case { const char* py; const char* want; };
    const Case cases[] = {
        {"jintianbangnizuodianshenme", "今天帮你做点什么"},  /* 用户报的原例 */
        {"woyaoxian",                  "我要先"},            /* xian 不拆 */
        {"woyaoqie",                   "我要切"},            /* qie 不拆 */
        {"woyaoqi'e",                  "我要企鹅"},          /* ' 才切 */
        {"nizaiganma",                 "你在干嘛"},
        {"womenmingtianxiawusandiankaihui", "我们明天下午三点开会"},
    };
    for (const auto& c : cases) {
        auto v = Sentence(e, c.py);
        Check(!v.empty() && std::strcmp(v[0].word, c.want) == 0,
              std::string("sentence ") + c.py + " = " + c.want,
              "实际=" + Dump(v, 3));
    }
    {
        /* 两个字不组句：wukai 会被解成「舞慨」这种，把五开挤出候选 */
        auto v = Sentence(e, "wukai");
        Check(v.empty(), "sentence wukai = 0（少于 3 字不出整句）",
              "条数=" + std::to_string(v.size()));
    }
    {
        auto v = Sentence(e, "woyaoxi'an");
        Check(Find(v, "我要西安") >= 0, "sentence woyaoqi'an 含 我要西安", Dump(v, 3));
    }
}

/* ------------------------------------------------------------------ */
/* 7. 学词写入校验                                                     */
/* ------------------------------------------------------------------ */

static void LearnAll(ImeEngine* e) {
    /* 该拒的：拼音键装不下这个词 */
    ime_learn(e, "neng", "能能用", 1.0f);   /* 1 音节塞 3 字，自动成词的产物 */
    ime_learn(e, "eng",  "能用",   1.0f);   /* eng 不是完整音节 */
    /* 该收的 */
    ime_learn(e, "neng", "能",     1.0f);
    ime_learn(e, "nh",   "你好",   1.0f);   /* 简拼：切不开也要收 */
    ime_learn(e, "fenghl", "风火轮", 1.0f); /* 混拼：同上 */
    ime_learn(e, "xi'an", "西安",  1.0f);   /* 键要存成 xian */
    ime_learn(e, "wukai", "五开",  1.0f);
    ime_learn(e, "wukai", "五开",  1.0f);
}

static void TestLearnWrite(const std::string& user_path) {
    Section("学词写入校验（neng → 能能用 这个垃圾项的来源）");

    const std::string txt = ReadAll(user_path);
    Check(txt.find("能能用") == std::string::npos,
          "learn neng→能能用 拒收", "user.txt 里出现了该词");
    /* eng→能用 这类"键根本切不开"的条目，Learn 端是放行的（简拼 nh、混拼
       fenghl 也切不开，必须能学），靠查询端 WordFitsPinyinQuery 过滤掉，
       所以这里查的是"打出来看不见"，不是"文件里没有"。 */
    Check(txt.find("neng\t能\t") != std::string::npos,
          "learn neng→能 收下", "");
    Check(txt.find("nh\t你好\t") != std::string::npos,
          "learn nh→你好 收下（简拼）", "");
    Check(txt.find("fenghl\t风火轮\t") != std::string::npos,
          "learn fenghl→风火轮 收下（混拼）", "");
    Check(txt.find("xian\t西安\t") != std::string::npos &&
              txt.find("xi'an") == std::string::npos,
          "learn xi'an→西安 存成键 xian（不带引号）", "");
}

static void TestLearnedRank(ImeEngine* e) {
    Section("学过的词要置顶");

    auto v = Phrase(e, "wukai");
    const int i = Find(v, "五开");
    Check(i == 0, "phrase wukai 首位=五开（学两次后）", Dump(v));
    if (i >= 0) {
        Check(v[(size_t)i].is_user == 1, "五开 is_user=1", "");
    }
    auto n = Phrase(e, "neng");
    Check(First(n) == "能", "phrase neng 首位=能", Dump(n));
    Check(Find(n, "能能用") < 0, "phrase neng 不含 能能用", Dump(n));

    /* eng→能用 会被写入（Learn 端给简拼/混拼开口子），但必须查不出来 */
    auto g = Phrase(e, "eng");
    Check(Find(g, "能用") < 0, "phrase eng 不显示 能用（查询端过滤）", Dump(g));
}

/* ------------------------------------------------------------------ */
/* 8. 老用户库里的垃圾条目：查询时过滤                                 */
/* ------------------------------------------------------------------ */

static void TestLegacyFilter(const std::string& data, const std::string& dir) {
    Section("旧词库垃圾条目（查询端过滤，不用手清词库）");

    const std::string up = dir + "/user_legacy.txt";
    {
        std::ofstream f(up.c_str(), std::ios::binary | std::ios::trunc);
        f << "neng\t能能用\t1\n";
        f << "weishenm\t未什么\t1\n";
        f << "zenm\t怎么\t1\n";
    }
    std::remove((dir + "/user_legacy.dat").c_str());

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "打开 legacy 用户库", ""); return; }

    auto a = Phrase(eng.e, "neng");
    Check(Find(a, "能能用") < 0, "旧库 neng→能能用 被过滤", Dump(a));
    Check(First(a) == "能", "旧库 neng 首位=能", "首位=" + First(a));

    auto b = Phrase(eng.e, "weishenm");
    Check(Find(b, "未什么") < 0, "旧库 weishenm→未什么 被过滤", Dump(b));
    Check(Find(b, "为什么") >= 0, "旧库 weishenm 仍出 为什么", Dump(b));

    /* 截断键：词典本身有 zenm→怎么，过滤用户库那条不影响功能 */
    auto c = Phrase(eng.e, "zenm");
    Check(Find(c, "怎么") >= 0, "zenm 仍出 怎么（词典自带）", Dump(c));
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* 表情索引是可选数据，缺失时 query 应返回 0 而不是崩溃 */
static void TestEmoji(ImeEngine* e) {
    Section("表情关键词检索（emoji.bin）");
    ImeCandidate out[8];

    int n = ime_query_emoji(e, "meigui", 8, out);
    Check(n > 0 && std::strcmp(out[0].word, "🌹") == 0, "meigui 首选 🌹");

    n = ime_query_emoji(e, "rose", 8, out);
    Check(n > 0 && std::strcmp(out[0].word, "🌹") == 0, "rose 首选 🌹");

    n = ime_query_emoji(e, "weixiao", 8, out);
    bool smile = false;
    for (int i = 0; i < n; ++i) {
        if (std::strcmp(out[i].word, "☺️") == 0) smile = true;
    }
    Check(smile, "weixiao 包含 ☺️");

    n = ime_query_emoji(e, "haha", 8, out);
    Check(n > 0 && std::strcmp(out[0].word, "😃") == 0, "haha 首选 😃");
}

/* ------------------------------------------------------------------ */

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif

    std::string data;
    std::string user_dir;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--verbose") == 0) g_verbose = true;
        else if (std::strcmp(argv[i], "--user") == 0 && i + 1 < argc) user_dir = argv[++i];
        else if (data.empty()) data = argv[i];
    }
    if (data.empty()) {
        std::printf("用法: test_regress <data_dir> [--verbose] [--user <dir>]\n");
        return 2;
    }
    while (!data.empty() && (data.back() == '/' || data.back() == '\\')) data.pop_back();
    if (user_dir.empty()) user_dir = TempDir();

    const std::string user = user_dir + "/user.txt";
    std::remove(user.c_str());
    std::remove((user_dir + "/user.dat").c_str());
    std::remove((user_dir + "/bigram.txt").c_str());

    std::printf("data=%s\nuser=%s\n", data.c_str(), user.c_str());

    TestSyllables();

    {
        Eng eng(data, user);
        if (!eng.ok()) {
            std::printf("\n无法打开引擎，检查 data 目录\n");
            return 2;
        }
        TestSingleSyllable(eng.e);
        TestPhraseOrder(eng.e);
        TestCorrect(eng.e);
        TestAbbrevMix(eng.e);
        TestSentence(eng.e);
        TestEmoji(eng.e);
        LearnAll(eng.e);
    }

    TestLearnWrite(user);

    {
        Eng eng(data, user);
        if (eng.ok()) TestLearnedRank(eng.e);
        else Check(false, "重新打开学词后的用户库", "");
    }

    TestLegacyFilter(data, user_dir);

    std::printf("\n----------------------------------------\n");
    std::printf("通过 %d 条，失败 %d 条\n", g_pass, g_fail);
    if (g_fail == 0) std::printf("全部通过\n");
    return g_fail ? 1 : 0;
}

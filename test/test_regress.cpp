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
#include "ime_session.h"
#include "ime_internal.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <fstream>
#include <set>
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

static std::vector<ImeCandidate> AbbrevSentence(ImeEngine* e, const char* py,
                                                int max = 4) {
    std::vector<ImeCandidate> v((size_t)max);
    int n = ime_query_abbrev_sentence(e, py, max, v.data());
    v.resize(n > 0 ? (size_t)n : 0);
    return v;
}

static std::vector<ImeCandidate> Unified(ImeEngine* e, const char* py, int max = 32) {
    std::vector<ImeCandidate> v((size_t)max);
    int n = ime_query_unified(e, py, max, v.data());
    v.resize(n > 0 ? (size_t)n : 0);
    return v;
}

static std::vector<ImeCandidate> Exact(ImeEngine* e, const char* py, int max = 16) {
    std::vector<ImeCandidate> v((size_t)max);
    int n = ime_query(e, py, IME_QUERY_EXACT, 0, max, v.data());
    v.resize(n > 0 ? (size_t)n : 0);
    return v;
}

static std::vector<ImeCandidate> Prefix(ImeEngine* e, const char* py, int max = 32) {
    std::vector<ImeCandidate> v((size_t)max);
    int n = ime_query(e, py, IME_QUERY_PREFIX, 0, max, v.data());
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
        {"dei",           "dei",              "得（děi）不能被拆成 de|i"},
        {"lve",           "lve",              "v 代 ü：lüe（略）整个音节不拆成 lv|e"},
        {"nve",           "nve",              "v 代 ü：nüe（虐）整个音节不拆成 nv|e"},
        {"lveduo",        "lve|duo",          "lve 作为音节参与多音节切分"},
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

    /* 一批"整串就是一个合法音节"的输入：全拼要出常用字，不能被拆成
       da|o、la|o 之类（dao 的历史 bug 是拆成"蛋糕偶"）。 */
    struct WholeSyl { const char* py; const char* want; };
    const WholeSyl whole[] = {
        {"dao", "到"}, {"lao", "老"}, {"hao", "好"}, {"guo", "过"},
        {"die", "跌"}, {"xue", "学"}, {"tian", "天"},
    };
    for (const auto& c : whole) {
        auto v = Phrase(e, c.py);
        Check(First(v) == c.want,
              std::string("phrase ") + c.py + " 首位=" + c.want, "首位=" + First(v));
        Check(Sentence(e, c.py).empty(),
              std::string("整句 ") + c.py + " 不硬拆成两段");
    }

    /* 得 读 dei（"我得走了"）：整串是合法音节，选中要吃掉三个字母。
       以前音节表里没有 dei，dei 退化成前缀 de，选「得」只吃两个字母，
       i 留在缓冲里跟着上屏。 */
    {
        auto v = Phrase(e, "dei");
        Check(First(v) == "得", "phrase dei 首位=得", "首位=" + First(v));
        Check(!v.empty() && v[0].pinyin_len == 3,
              "phrase dei 得 consume=3",
              "plen=" + (v.empty() ? std::string("-")
                                   : std::to_string(v[0].pinyin_len)));
        auto u = Unified(e, "dei", 8);
        Check(First(u) == "得", "unified dei 首位=得", Dump(u));
        Check(!u.empty() && u[0].pinyin_len == 3, "unified dei 得 consume=3", Dump(u));
    }

    /* v 代 ü：lüe → lve、nüe → nve。以前音节表只有 lv/nv、没有 lve/nve，
       lve 被切成 lv|e，只出「率 绿 律」，打不出「略」。 */
    {
        auto v = Phrase(e, "lve");
        Check(First(v) == "略", "phrase lve 首位=略", "首位=" + First(v));
        Check(!v.empty() && v[0].pinyin_len == 3,
              "phrase lve 略 consume=3",
              "plen=" + (v.empty() ? std::string("-")
                                   : std::to_string(v[0].pinyin_len)));
        auto u = Unified(e, "lve", 8);
        Check(First(u) == "略", "unified lve 首位=略", Dump(u));
        Check(!u.empty() && u[0].pinyin_len == 3, "unified lve 略 consume=3", Dump(u));
    }
    {
        auto v = Phrase(e, "nve");
        Check(First(v) == "虐", "phrase nve 首位=虐", "首位=" + First(v));
        auto u = Unified(e, "nve", 8);
        Check(First(u) == "虐", "unified nve 首位=虐", Dump(u));
    }
    {
        auto v = Phrase(e, "lveduo");
        Check(First(v) == "掠夺", "phrase lveduo 首位=掠夺", Dump(v));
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
    {
        /* 干净全拼的模糊纠正不得抢位：aiwanbuwan 是能整段切出合法音节的
           输入（爱玩不玩，整句分 -1.7），d=1 邻键词 你玩不玩（原始词典
           权重 102，折算 log10 词频才 1.0）曾被跨尺度比较恒判「更优」顶到
           首位。折算后门槛 4.0：精确读法在前，纠正词仍由词组阶段给出。 */
        auto v = Unified(e, "aiwanbuwan", 12);
        Check(First(v) == "爱玩不玩", "unified aiwanbuwan 首位=爱玩不玩",
              "首位=" + First(v));
        const int i = Find(v, "你玩不玩");
        Check(i > 0, "unified aiwanbuwan 你玩不玩 不置顶但保留",
              "位置=" + std::to_string(i));
    }
    {
        /* 真打错照旧让位给纠正：fenghangling 整句分 -3.4，凤凰岭折算词频
           2.8，差 6.2 > 4.0 门槛，纠正必须仍置顶。 */
        auto v = Unified(e, "fenghangling", 12);
        Check(First(v) == "凤凰岭", "unified fenghangling 首位=凤凰岭",
              "首位=" + First(v));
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
/* 6. 声母整句                                                         */
/* ------------------------------------------------------------------ */

static void TestAbbrevSentence(ImeEngine* e) {
    Section("声母整句（首字母 -> 一句话）");

    struct Case { const char* py; const char* want; };
    const Case cases[] = {
        {"wsm",         "为什么"},
        {"wm",          "我们"},
        {"sm",          "什么"},
        {"nhma",        "你好吗"},        /* 混打：nh + ma（你好|吗） */
        {"jintiantq",   "今天天气"},      /* 混打：jintian + tq */
        {"weishenm",    "为什么"},        /* 混打：weishen + m */
        {"zhongguorm",  "中国人民"},      /* 混打：zhongguo + rm */
        {"pingpq",      "乒乓球"},        /* 混打：单音节全拼前缀 ping + pq */
        {"yingwd",      "英伟达"},        /* 混打：ying + wd（Windows 上曾完全不出） */
        {"zhrmghg",     "中华人民共和国"}, /* 整串正好是长词全部声母：整词优先 */
        {"zgrmjfj",     "中国人民解放军"},
    };
    for (const auto& c : cases) {
        auto v = AbbrevSentence(e, c.py, 3);
        Check(!v.empty() && std::strcmp(v[0].word, c.want) == 0,
              std::string("abbrev-sentence ") + c.py + " = " + c.want,
              "实际=" + Dump(v, 3));
    }
    {
        auto v = AbbrevSentence(e, "wsm", 3);
        Check(!v.empty() && v[0].pinyin_len == 3,
              "声母整句 pinyin_len=整串长度", Dump(v, 3));
    }
    {
        /* nhma 现在有整词命中 你好吗（nh + ma 混打），仍保留备选 */
        auto v = AbbrevSentence(e, "nhma", 3);
        Check(v.size() >= 2 && v[1].weight <= v[0].weight + 1e-4f,
              "声母整句权重非递增（多段输入仍给备选）", Dump(v, 3));
    }
    {
        /* 整串恰好是一个词时，不许再拼「词典里没有的串」：rmjfj 只有
           人民解放军，不能再冒出 人们 + 解放军 拼出来的 人们解放军 */
        auto v = AbbrevSentence(e, "rmjfj", 3);
        Check(v.size() == 1 && std::strcmp(v[0].word, "人民解放军") == 0,
              "整词命中时不再给拼凑的备选（rmjfj）", Dump(v, 3));
        auto wm = AbbrevSentence(e, "wm", 4);
        Check(Find(wm, "我们") == 0 && Find(wm, "完美") >= 0,
              "多个整词都保留（wm：我们 / 完美）", Dump(wm, 4));
    }

    /* 守卫：非纯小写、长度越界都返回 0 */
    Check(AbbrevSentence(e, "a", 3).empty(), "声母整句 长度<2 返回 0");
    Check(AbbrevSentence(e, "Wsm", 3).empty(), "声母整句 大写返回 0");
    Check(AbbrevSentence(e, "ws1", 3).empty(), "声母整句 含数字返回 0");
    /* 整串本身是合法全拼时不能走声母整句：dao 不该被拆成 da|o 出"蛋糕偶" */
    Check(AbbrevSentence(e, "dao", 3).empty(), "合法全拼 dao 不进入声母整句");
    Check(AbbrevSentence(e, "nihao", 3).empty(), "合法全拼 nihao 不进入声母整句");
    /* 更多"单音节但能硬拆两段"的输入（la|o、di|e、xi|an…），必须全部归全拼 */
    const char* whole_syl[] = {"lao", "hao", "guo", "die", "xue",
                               "xian", "tian", "dian", "nian", "duo"};
    for (const char* s : whole_syl) {
        Check(AbbrevSentence(e, s, 3).empty(),
              std::string("合法音节 ") + s + " 不进入声母整句");
    }
    Check(AbbrevSentence(e, "aaaaaaaaaaaaaaaaaaaaaaaaa", 3).empty(),
          "声母整句 长度>24 返回 0");
    Check(AbbrevSentence(e, "wsm", 1).size() == 1,
          "声母整句 max_results=1 只返回 1 条");
}

/* ------------------------------------------------------------------ */
/* 6b. 整词命中：候选只能是词典里真有的词                              */
/* ------------------------------------------------------------------ */

/* 用户原话：「既然 rmjfj 能完美匹配到词典里的词，为什么还要再出一个
   词典里没有的？这不和逻辑。」
   症状：rmjfj 第一位是 人民解放军，后面还跟着 人们解放军 —— 词库里
   没有这个词，是解码器把 人们 + 解放军 两段临时粘起来的。根因是
   DecodeInitials 的裁剪逻辑写了「至少保留 2 条备选」，不管整串是不是
   已经被一个词吃干净。

   规则（改回去就会红）：
     整串恰好等于某个词的完整声母时，每条候选都必须是「key 正好等于
     输入、字数等于字母数」的词典词 —— 拼接出来的句子一条都不许有。
   反向也守住：没有整词命中的输入（wsmz）仍要给多段备选，
   不能矫枉过正变成只认整词。 */
static void TestWholeWordOnly(ImeEngine* e) {
    Section("整词命中：候选必须是词典词，不许拼凑");

    /* 最后一条是这次的原样本，单列出来最直观 */
    Check(Find(AbbrevSentence(e, "rmjfj", 4), "人们解放军") < 0,
          "rmjfj 不再冒出拼接的「人们解放军」",
          Dump(AbbrevSentence(e, "rmjfj", 4), 4));

    const char* whole_inputs[] = {
        "rmjfj",     /* 人民解放军 */
        "zgrmjfj",   /* 中国人民解放军 */
        "zgrm",      /* 中国人民 */
        "wsm",       /* 为什么 */
        "zhrmghg",   /* 中华人民共和国 */
        "wm",        /* 我们 / 文明 / 完美 / 外面，全部是整词 */
    };
    for (const char* in : whole_inputs) {
        const int letters = (int)std::strlen(in);
        auto v = AbbrevSentence(e, in, 4);
        Check(!v.empty(), std::string("整词输入 ") + in + " 有候选", Dump(v, 4));
        if (v.empty()) continue;

        /* 词典里 key 恰好等于这串声母、且字数等于字母数的词 */
        std::set<std::string> dict;
        ImeCandidate buf[32];
        const int dn = ime_query_abbrev(e, in, 32, buf);
        for (int i = 0; i < dn; ++i) {
            if (CountChars(buf[i].word) == letters) dict.insert(buf[i].word);
        }
        std::string dict_list;
        for (const auto& w : dict) dict_list += (dict_list.empty() ? "" : "/") + w;
        Check(!dict.empty(), std::string("词库里存在 ") + in + " 的整词", dict_list);

        for (const auto& c : v) {
            Check(dict.count(c.word) == 1,
                  std::string("整词输入 ") + in + " 的候选「" + c.word +
                      "」是词典词（不是拼接出来的）",
                  "词典整词=" + dict_list);
            Check(CountChars(c.word) == letters && c.pinyin_len == letters,
                  std::string("整词输入 ") + in + " 的候选「" + c.word +
                      "」吃满整串（字数=字母数，pinyin_len 也是）",
                  Dump(v, 4));
        }
    }

    /* 整串是一个词时，排序第一位必须也是整词（词库里没有的串不许当首选） */
    {
        auto v = AbbrevSentence(e, "zgrmjfj", 4);
        Check(!v.empty() && std::strcmp(v[0].word, "中国人民解放军") == 0,
              "zgrmjfj 首位=中国人民解放军", Dump(v, 4));
    }

    /* 反向守卫：没有整词命中的输入，多段备选必须还在
       （nhma 没有整词、wsmz 也没有；这种输入本来就该靠解码器拼句子） */
    const char* multi_inputs[] = {"nhma", "wsmz"};
    for (const char* in : multi_inputs) {
        auto v = AbbrevSentence(e, in, 4);
        Check(v.size() >= 2,
              std::string("无整词命中时仍给多段备选：") + in, Dump(v, 4));
    }
}

/* ------------------------------------------------------------------ */
/* 6b2. 多音字白名单：假读音不能进候选                                  */
/* ------------------------------------------------------------------ */

static void TestPolyphoneWhitelist(ImeEngine* e) {
    Section("多音字读音白名单");

    /* 词级拼音表噪声（如「坚定地: jiān deng de」）曾把「定」统计成 deng，
       导致打 deng 时候选末尾出现「定」。pinyin_full 白名单必须挡住假读音。 */
    auto deng = Unified(e, "deng", 64);
    Check(Find(deng, "定") < 0,
          "deng 候选中不出「定」", Dump(deng, 12));

    auto ding = Unified(e, "ding", 64);
    Check(!ding.empty() && std::strcmp(ding[0].word, "定") == 0,
          "ding 首候选仍是「定」", Dump(ding, 5));

    /* 真正的多音字不受白名单影响 */
    auto tan = Unified(e, "tan", 64);
    Check(Find(tan, "弹") >= 0, "tan 仍能出「弹」", Dump(tan, 8));
    auto hang = Unified(e, "hang", 64);
    Check(Find(hang, "行") >= 0, "hang 仍能出「行」", Dump(hang, 8));
    auto chong = Unified(e, "chong", 64);
    Check(Find(chong, "重") >= 0, "chong 仍能出「重」", Dump(chong, 8));
}

/* ------------------------------------------------------------------ */
/* 6c. 统一入口（所有外壳唯一调用点）                                   */
/* ------------------------------------------------------------------ */

static void TestUnified(ImeEngine* e) {
    Section("统一入口 ime_query_unified（各平台只调这一个）");

    struct Case { const char* py; const char* want; };
    const Case cases[] = {
        {"rmjfj",     "人民解放军"},
        {"jiefj",     "解放军"},
        {"wsm",       "为什么"},
        {"dao",       "到"},
        {"fenghl",    "风火轮"},
        {"rensqhlyx", "人似秋鸿来有信"},
        {"nihao",     "你好"},
        {"zhongguo",  "中国"},
        {"zgrm",      "中国人民"},
    };
    for (const auto& c : cases) {
        auto v = Unified(e, c.py, 32);
        Check(!v.empty() && std::strcmp(v[0].word, c.want) == 0,
              std::string("unified ") + c.py + " = " + c.want,
              "实际=" + Dump(v, 5));
        /* 按词去重：同一个词不能出现两次 */
        bool dup = false;
        for (size_t i = 0; i < v.size() && !dup; ++i) {
            for (size_t j = i + 1; j < v.size(); ++j) {
                if (std::strcmp(v[i].word, v[j].word) == 0) { dup = true; break; }
            }
        }
        Check(!dup, std::string("unified ") + c.py + " 结果无重复",
              Dump(v, 8));
    }
    Check(Unified(e, "rmjfj", 3).size() <= 3, "unified 遵守 max_results=3");
    Check(Unified(e, "rmjfj", 1).size() == 1,
          "unified max_results=1 只返回 1 条");

    /* 整串切不出音节（dhixian 的 dhi 不是合法音节）也要走编辑距离纠正：
       距离 1 就是 shixian，必须给得出「实现」 */
    {
        auto v = Unified(e, "dhixian", 8);
        bool found = false;
        for (const auto& c : v) {
            if (std::strcmp(c.word, "实现") == 0) { found = true; break; }
        }
        Check(found, "dhixian 模糊纠正出「实现」", Dump(v, 5));
    }

    /* 部分音节合法、后面是含元音的非法块（hai|jeyia）也要纠正 */
    {
        auto v = Unified(e, "haijeyia", 12);
        bool found = false;
        for (const auto& c : v) {
            if (std::strcmp(c.word, "还可以啊") == 0) { found = true; break; }
        }
        Check(found, "haijeyia 模糊纠正出「还可以啊」", Dump(v, 5));
    }
    /* 漏打一个字母（damoxng 的 xng=xing）：词库里没有 damoxing 这个键
       （大模型是整句拼出来的），只能先把残音节补全再整句解码。 */
    {
        auto v = Unified(e, "damoxng", 16);
        Check(!v.empty() && First(v) == "大模型",
              "damoxng 补字母还原 大模型", Dump(v, 6));
        auto w = Unified(e, "damoxing", 16);
        Check(!w.empty() && First(w) == "大模型",
              "damoxing 近分按搭配紧密度：大模型 > 打模型", Dump(w, 6));
    }
    /* 整个音节按错一个相邻键（shsng 的第二个 s≈a）：整串不是合法音节，
       应把纠正成 shang 后的单字/词补进候选，不能只剩生僻缩写词。 */
    {
        auto v = Unified(e, "shsng", 16);
        Check(Find(v, "上") >= 0 && Find(v, "商") >= 0,
              "shsng 单音节相邻键纠正补出 上/商", Dump(v, 10));
        auto w = Unified(e, "shng", 16);
        Check(Find(w, "上") >= 0, "shng 漏一个字母也补出 上", Dump(w, 10));
        auto s = Unified(e, "sang", 16);
        Check(Find(s, "上") < 0, "sang 整词命中不掺模糊", Dump(s, 8));
    }
    /* 缩写里首音节打错一个相邻键（mi ≈ mo）：mihss 要能纠出「模糊…」，
       而不是只剩 米/迷/密 这些全拼前缀单字。这条路径靠"音节级模糊混打"：
       mi 取 mo 的相邻键变体 + 后缀 hss 声母 → 模糊|搜索。 */
    {
        auto v = Unified(e, "mihss", 16);
        Check(!v.empty() && First(v) == "模糊搜索",
              "mihss 模糊纠正后首位=模糊搜索", Dump(v, 8));
    }
    /* 非纯字母只查整词，不进入整句/声母路径 */
    auto bad = Unified(e, "ni3hao", 8);
    Check(bad.size() <= 8, "unified 非字母输入安全返回");

    /* 全拼长串 + 尾部声母：mianqiang / nengyong 都是完整拼音，
       必须按整词理解成「勉强能用…」，不能拆成 女儿+能够+用来 这种
       声母简写凑出来的病句（用户报的原例）。 */
    {
        auto v = Unified(e, "mianqiangnengyongl", 10);
        Check(!v.empty() && std::strncmp(v[0].word, "勉强能用",
                                         std::strlen("勉强能用")) == 0,
              "mianqiangnengyongl 首位=勉强能用…（全拼优先）",
              Dump(v, 5));
    }
    /* 全拼本身：整句路径给出的「勉强能用」仍要在候选里
       （模糊纠正按新规则排前，但精确句不能被丢掉） */
    {
        auto v = Unified(e, "mianqiangnengyong", 10);
        Check(Find(v, "勉强能用") >= 0,
              "mianqiangnengyong 整句仍在候选中", Dump(v, 5));
    }

    /* 全拼前缀 + 声母尾：yihou(全拼) + zen(全拼) + mb(声母) → 以后怎么办，
       不能让 总额(ze)+那么(nm)+不(b) 这种纯声母凑句抢到第一。
       规则是通用的「全拼覆盖越多分越高」，不是针对某个字符串写死。 */
    {
        auto v = Unified(e, "yihouzenmb", 10);
        Check(!v.empty() && std::strcmp(v[0].word, "以后怎么办") == 0,
              "yihouzenmb 首位=以后怎么办", Dump(v, 5));
        auto v2 = Unified(e, "yihouzenm", 10);
        Check(!v2.empty() && std::strcmp(v2[0].word, "以后怎么") == 0,
              "yihouzenm 首位=以后怎么", Dump(v2, 5));
    }

    /* 反向混打：第一个音节只打声母、后面按全拼（yhou = y + hou → 以后） */
    {
        auto v = Unified(e, "yhou", 8);
        Check(!v.empty() && std::strcmp(v[0].word, "以后") == 0,
              "yhou 首位=以后（声母+全拼）", Dump(v, 5));
        auto v2 = Unified(e, "yhouzenmb", 8);
        Check(!v2.empty() && std::strcmp(v2[0].word, "以后怎么办") == 0,
              "yhouzenmb 首位=以后怎么办", Dump(v2, 5));
        auto v3 = Unified(e, "xhuan", 8);
        Check(!v3.empty() && std::strcmp(v3[0].word, "喜欢") == 0,
              "xhuan 首位=喜欢（声母+全拼）", Dump(v3, 5));
    }

    /* zh / ch / sh 是双字母声母，要当整体声母匹配，不能拆成两个字母：
       ceshyl = ce + sh + y + l → 测试用例。
       但"拆开读"的路径也要保留（cshyl = 测试(cs) + 用例(yl)），
       两种读法都进候选，最后按分数排序。 */
    {
        auto v = Unified(e, "ceshyl", 8);
        Check(!v.empty() && std::strcmp(v[0].word, "测试用例") == 0,
              "ceshyl 首位=测试用例（sh 整体声母）", Dump(v, 5));
        auto v2 = Unified(e, "shouj", 8);
        Check(!v2.empty() && std::strcmp(v2[0].word, "手机") == 0,
              "shouj 首位=手机（sh 整体声母）", Dump(v2, 5));
        auto v3 = Unified(e, "cshyl", 8);
        Check(!v3.empty() && std::strcmp(v3[0].word, "测试用例") == 0,
              "cshyl 首位=测试用例（拆开读：测试+用例）", Dump(v3, 5));
    }
}

/* 3 字以上词的组合覆盖：每个音节可以是"全拼"或"只打首字母"，
   排列组合生成全部 2^k-1 种输入，断言词都能命中（前 8 条内）。
   这里只是测试生成方式穷举，算法本身是按音节搜索 + 拼音校验，不做规则穷举。 */
static void TestMixedCombinations(ImeEngine* e) {
    Section("全拼/声母组合覆盖（3 字以上词）");

    struct Word { const char* word; const char* const* syl; int k; };
    static const char* kZenmeban[] = {"zen", "me", "ban"};
    static const char* kJiefangjun[] = {"jie", "fang", "jun"};
    static const char* kJisuanji[] = {"ji", "suan", "ji"};
    static const char* kRengongzhineng[] = {"ren", "gong", "zhi", "neng"};
    static const char* kRenminjiefangjun[] = {"ren", "min", "jie", "fang", "jun"};
    static const char* kZhrmghg[] = {"zhong", "hua", "ren", "min", "gong", "he", "guo"};
    const Word words[] = {
        {"怎么办", kZenmeban, 3},
        {"解放军", kJiefangjun, 3},
        {"计算机", kJisuanji, 3},
        {"人工智能", kRengongzhineng, 4},
        {"人民解放军", kRenminjiefangjun, 5},
        {"中华人民共和国", kZhrmghg, 7},
    };

    for (const auto& w : words) {
        int total = 0, miss = 0, skipped = 0;
        std::string miss_input;
        for (int mask = 1; mask < (1 << w.k); ++mask) {
            std::string in;
            for (int j = 0; j < w.k; ++j) {
                in += (mask & (1 << j)) ? w.syl[j] : std::string(1, w.syl[j][0]);
            }
            /* 整串本身能按全拼整句解析时，按产品规则优先全拼
               （dao 不许拆成 da'o），不把这种输入算作组合用例 */
            ImeCandidate sbuf[1];
            if (ime_query_sentence(e, in.c_str(), 1, sbuf) > 0) {
                ++skipped;
                continue;
            }
            auto v = Unified(e, in.c_str(), 8);
            bool hit = false;
            for (const auto& c : v)
                if (std::strcmp(c.word, w.word) == 0) { hit = true; break; }
            ++total;
            if (!hit) {
                ++miss;
                if (miss_input.empty()) miss_input = in;
            }
        }
        Check(miss == 0, std::string(w.word) + " 组合命中（" +
                             std::to_string(total - miss) + "/" +
                             std::to_string(total) + "，合法全拼跳过 " +
                             std::to_string(skipped) + "）" +
                             (miss ? " 首个未命中=" + miss_input : ""));
    }
}

/* ------------------------------------------------------------------ */
/* 6b. 中英混输（英文词嵌入拼音句，需 eng.bin 在场）                  */
/* ------------------------------------------------------------------ */
static void TestEnglishMix(ImeEngine* e, const std::string& data) {
    Section("中英混输（英文词嵌入拼音句）");
    FILE* ep = fopen((data + "/eng.bin").c_str(), "rb");
    const bool has_eng = (ep != nullptr);
    if (ep) fclose(ep);
    if (!has_eng) {
        std::printf("  [skip] eng.bin 不在场，跳过中英混输用例（混输自动关闭）\n");
        return;
    }
    /* opt-in 默认：清单不存在时全禁用。混输要 eng.bin 在场且 english 启用，
       往引擎实际扫描的数据目录建一份只列 english 的清单（跑完删掉）。 */
    std::string en_list;
    for (const auto& d : e->pro.dirs()) {
        const std::string pro = d + "/pro";
        MAKE_DIR(pro.c_str());
        const std::string p = pro + "/enabled.txt";
        FILE* f = fopen(p.c_str(), "wb");
        if (f) { fputs("english\n", f); fclose(f); en_list = p; break; }
    }
    /* 每例：拼音串 → 期望混排候选，断言它出现在前 8 候选里。
       混输准入 freq>=1 全放行 + 四道 junk 防线（去重替换/同形词低频过滤/
       回溯约束/端侧模型负向过滤），见 ime_query.cpp
       MixedEnglishSentenceCandidates 的注释。deliverable 不在词表里、
       由 deliver+able 相邻双词拼接覆盖。 */
    struct Case { const char* py; const char* expect; };
    const Case cases[] = {
        {"zhegerenhaomean",           "这个人好mean"},
        {"zhegefanganhaorandom",      "这个方案好random"},
        {"zhexuyaonimensupportyixia", "这需要你们support一下"},
        {"dengwenjianloadyixia",      "等文件load一下"},
        {"nilaishareyixia",           "你来share一下"},
        {"womendeprojectdedeadlineshishenmeshihou",
         "我们的project的deadline是什么时候"},
    };
    for (const auto& c : cases) {
        auto v = Unified(e, c.py, 8);
        bool hit = false;
        for (const auto& cand : v)
            if (std::strcmp(cand.word, c.expect) == 0) { hit = true; break; }
        Check(hit, std::string(c.py) + " → " + c.expect,
              hit ? "" : "期望混排候选未进前 8");
    }
    if (!en_list.empty()) std::remove(en_list.c_str());
}

/* ------------------------------------------------------------------ */
/* 7. 整句组句                                                         */
/* ------------------------------------------------------------------ */

static void TestSentence(ImeEngine* e) {
    Section("整句组句");

    struct Case { const char* py; const char* want; };
    const Case cases[] = {
        {"jintianbangnizuodianshenme", "今天帮你做点什么"},  /* 用户报的原例 */
        {"woyaoxian",                  "我要西安"},          /* xian 可拆：整音节边挂 2 字词 */
        {"woyaoqie",                   "我要企鹅"},          /* qie→qi|e */
        {"woyaoqi'e",                  "我要企鹅"},          /* 手打 ' 同样生效 */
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

    /* 句尾单键错（ke 打成 le 的相邻键）：纠错永远是兜底——拼音能精确
       解出整句时，精确句在前，纠正句紧跟其后，绝不插到最前。
       （yiqichiha 反馈：打对了的拼音，纠错结果置顶盖住用户打的字） */
    {
        struct Case { const char* py; const char* exact; const char* fix; };
        const Case fixes[] = {
            {"woyaochifanke", "我要吃饭可", "我要吃饭了"},
            {"chifanke",      "吃饭可",      "吃饭了"},
            {"wanshangke",    "晚上可",      "晚上了"},
        };
        for (const auto& c : fixes) {
            auto v = Unified(e, c.py, 16);
            Check(!v.empty() && std::strcmp(v[0].word, c.exact) == 0 &&
                      Find(v, c.fix) > 0,
                  std::string("句尾纠错兜底 ") + c.py + " 首位=" + c.exact +
                  " 且含 " + c.fix,
                  Dump(v, 6));
        }
        /* 末尾已是完整词（时刻）不能被动；打对了的 le 也不能变 */
        auto z = Unified(e, "zheshike", 16);
        Check(!z.empty() && First(z) == "这时刻",
              "句尾纠错不误伤 zheshike=这时刻", Dump(z, 6));
        auto r = Unified(e, "woyaochifanle", 16);
        Check(!r.empty() && First(r) == "我要吃饭了",
              "句尾纠错不影响正确输入 woyaochifanle", Dump(r, 6));
        /* 相邻键纠正不能把实义词顶掉：dongsitong 想打「东四通/东四同」，
           「用」字频更高，但纠正后仍是单字拼凑（score 不转正），
           不能把 tong 纠成 yong 顶成「东四用」。 */
        auto dt = Unified(e, "dongsitong", 16);
        Check(!dt.empty() && First(dt) == "东四同",
              "句尾纠错不误纠 dongsitong（首位=东四同，不是 东四用）", Dump(dt, 6));
    }
    {
        /* 打对了拼音 → 精确读法永远优先（永远对的优先）：yiqichiha 的
           「一起吃哈」(哈 词典词频 3.79) 必须排在「一起吃虾」(虾蟆 há 音，
           2.70) 前——搭配紧密度翻盘只允许发生在词频接近的读法之间。 */
        auto v = Unified(e, "yiqichiha", 16);
        Check(!v.empty() && std::strcmp(v[0].word, "一起吃哈") == 0,
              "yiqichiha 首位=一起吃哈（打对了，精确读法置顶）", Dump(v, 6));
        int ih = Find(v, "一起吃哈"), ix = Find(v, "一起吃虾");
        Check(ih >= 0 && ix > ih, "yiqichiha 一起吃哈 排在 一起吃虾 前",
              Dump(v, 6));
    }

    /* n-best 重排（word_bigram.bin + word_trigram.bin）：DP 里的搭配加分必须封顶、
       只看前一个词；整句解完后再对完整候选句用「未封顶二元 + 三元搭配」重排。
       下面三条曾经分别错成「现在机电了 / 明天吉安 / 这时我的责任」：
       词频差只有 0.03 量级，靠三元「现在|几点|了」和词对「明天|见」「这是|我的」翻回来。 */
    {
        struct Case { const char* py; const char* want; };
        const Case reranked[] = {
            {"xianzaijidianle", "现在几点了"},
            {"mingtianjian",    "明天见"},
            {"zheshiwodezeren", "这是我的责任"},
        };
        for (const auto& c : reranked) {
            auto v = Sentence(e, c.py);
            Check(!v.empty() && std::strcmp(v[0].word, c.want) == 0,
                  std::string("n-best 重排 ") + c.py + " 首位=" + c.want,
                  "实际=" + Dump(v, 3));
        }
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

static void TestJunkUserWords(const std::string& data) {
    Section("用户词库脏数据过滤（半行 UTF-8 / 标点开头的乱码不许进候选）");

    const std::string dir = TempDir() + "/junkuser";
    MAKE_DIR(dir.c_str());
    const std::string path = dir + "/user.txt";
    std::remove(path.c_str());
    std::remove((dir + "/user.dat").c_str());
    {
        std::ofstream f(path, std::ios::binary);
        f << "bzq\t比之前\t1\n";
        f << "bzq\t\xE6\xAF\t80\n";     /* 断电写坏的半行：非法 UTF-8 */
        f << "bzq\t!埪\t80\n";          /* ASCII 标点开头的脏词 */
    }

    Eng eng(data, path);
    if (!eng.ok()) return;

    auto v = Unified(eng.e, "bizhiqian", 12);
    Check(Find(v, "比之前") >= 0, "bizhiqian 精确句仍在候选中（脏数据已过滤）",
          Dump(v, 12));
    bool junk = false;
    for (const auto& c : v) {
        std::string w(c.word);
        if (w.find('!') != std::string::npos ||
            w.find("\xE2") != std::string::npos) junk = true;
    }
    Check(!junk, "候选里没有乱码条目", Dump(v, 12));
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

/* 全拼学词（li→里）只能影响全拼，不能被声母整句当成"li 两个字母=里一个字" */
static void TestUserWordNotAbbrev(const std::string& data, const std::string& dir) {
    Section("全拼学词不能当缩写（li→里 不该让 lixg 变 里效果）");
    const std::string up = dir + "/user_li.txt";
    {
        std::ofstream f(up.c_str(), std::ios::binary | std::ios::trunc);
        f << "li\t里\t1\n";
    }
    std::remove((dir + "/user_li.dat").c_str());
    Eng eng(data, up);
    if (!eng.ok()) {
        Check(false, "打开 li 用户库", "");
        return;
    }
    auto v = AbbrevSentence(eng.e, "lixg", 5);
    Check(!v.empty() && First(v) == "理想国",
          "lixg 首位=理想国（用户词 li→里 不干扰）", Dump(v, 3));
    Check(Find(v, "里效果") < 0, "lixg 不含 里效果", Dump(v, 3));

    /* 单字只能按自己的完整拼音学；bj 不是兵的拼音，不能写成整词条目，
       否则下次打 bj 会把「兵」当成吃掉两个字母的整词顶掉「北京」。 */
    ime_learn(eng.e, "bj", "兵", 1.0f);
    auto u = Unified(eng.e, "bj");
    Check(First(u) == "北京", "误学 bj→兵 不生效，bj 首位=北京", Dump(u, 5));
    Check(Find(u, "兵") < 0, "bj 不含 兵", Dump(u, 5));

    ime_learn(eng.e, "bing", "兵", 1.0f);
    auto b = Exact(eng.e, "bing");
    Check(Find(b, "兵") >= 0, "bing→兵 正常学词", Dump(b, 5));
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
        /* 误选单字留下的垃圾缩写键：bj 不是兵的拼音 */
        f << "bj\t兵\t1\n";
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

    /* 单字误学条目（bj→兵）不能冒充整词把「北京」挤出第一 */
    auto d = Unified(eng.e, "bj");
    Check(First(d) == "北京", "旧库 bj→兵 被过滤，bj 首位=北京", Dump(d, 5));
    Check(Find(d, "兵") < 0, "旧库 bj→兵 不出 兵", Dump(d, 5));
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
/* 9. 基础接口契约                                                     */
/* ------------------------------------------------------------------ */

static void TestApiContract(ImeEngine* e, const std::string& data) {
    Section("基础接口契约（空参数 / 上限 / 打开失败）");

    ImeCandidate buf[8];

    Check(ime_query(nullptr, "de", IME_QUERY_EXACT, 0, 8, buf) == 0,
          "ime_query(NULL 引擎) = 0");
    Check(ime_query(e, nullptr, IME_QUERY_EXACT, 0, 8, buf) == 0,
          "ime_query(NULL 拼音) = 0");
    Check(ime_query(e, "de", IME_QUERY_EXACT, 0, 8, nullptr) == 0,
          "ime_query(NULL 输出) = 0");
    Check(ime_query(e, "de", IME_QUERY_EXACT, 0, 0, buf) == 0,
          "ime_query(max_results=0) = 0");
    Check(ime_query(e, "", IME_QUERY_EXACT, 0, 8, buf) == 0,
          "ime_query(空拼音) = 0");

    Check(ime_query_phrase(nullptr, "nihao", 8, buf) == 0,
          "ime_query_phrase(NULL 引擎) = 0");
    Check(ime_query_phrase(e, "", 8, buf) == 0, "phrase 空串 = 0");
    Check(ime_query_phrase(e, "!!", 8, buf) == 0, "phrase 非字母 = 0");
    Check(ime_query_phrase(e, "123", 8, buf) == 0, "phrase 纯数字 = 0");
    Check(ime_query_phrase(e, "nihao", 1, buf) == 1, "phrase max_results=1 生效");

    Check(ime_query_sentence(e, "jintiantianqi", 1, buf) == 1,
          "sentence max_results=1 生效");

    Check(ime_query_abbrev(e, "Nh", 8, buf) == 0, "abbrev 大写 = 0");
    Check(ime_query_abbrev(e, "n", 8, buf) == 0, "abbrev 单字母 = 0");
    Check(ime_query_abbrev(e, "nh", 1, buf) == 1, "abbrev max_results=1 生效");

    Check(ime_query_emoji(e, "", 8, buf) == 0, "emoji 空串 = 0");
    Check(ime_query_emoji(e, "zzzzzzzz", 8, buf) == 0, "emoji 无关键词 = 0");
    Check(ime_query_emoji(e, "meigui", 1, buf) == 1, "emoji max_results=1 生效");

    char syl[8][32];
    Check(ime_split_syllables("", syl, 8) == 0, "split 空串 = 0");
    Check(ime_split_syllables("'", syl, 8) == 0, "split 只有分隔符 = 0");
    Check(ime_split_syllables(nullptr, syl, 8) == 0, "split NULL = 0");
    const int sn = ime_split_syllables("zhongguorenmin", syl, 2);
    Check(sn == 2 && std::strcmp(syl[0], "zhong") == 0 &&
              std::strcmp(syl[1], "guo") == 0,
          "split 容量上限生效（只切前 2 个）", "n=" + std::to_string(sn));

    /* 坏路径必须明确失败，而不是返回半残引擎 */
    ImeEngine* bad = ime_open((data + "/no-such-base.fst").c_str(),
                              (data + "/no-such-keys.bin").c_str(),
                              (data + "/no-such-candidates.bin").c_str(), nullptr);
    Check(bad == nullptr, "ime_open 坏路径 = NULL");
    Check(ime_last_error()[0] != '\0', "ime_open 失败留下错误信息",
          std::string("err='") + ime_last_error() + "'");
    if (bad) ime_close(bad);
    ime_close(nullptr);
    Check(true, "ime_close(NULL) 不崩溃");
}

/* ------------------------------------------------------------------ */
/* 10. 排序：权重 / 精确优先 / 分层 / 稳定性                           */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* 九宫格（T9）：数字键 → 候选                                          */
/* ------------------------------------------------------------------ */

static std::vector<ImeCandidate> T9Query(ImeEngine* e, const char* digits,
                                         int max = 16) {
    std::vector<ImeCandidate> v((size_t)max);
    int n = ime_query_t9(e, digits, max, v.data());
    v.resize(n > 0 ? (size_t)n : 0);
    return v;
}

/* 常用汉字 UTF-8 三字节；够用来区分单字和多字词 */
static bool IsSingleChar(const char* w) { return std::strlen(w) == 3; }

static void TestT9(ImeEngine* e) {
    Section("九宫格：数字串展开 / 单音节给字 / 整串给词 / 非法输入");

    {
        /* 7464 = ping / qing，整串恰好是一个完整音节。手机输入法在这个
           位置给的是"平/请/清/评"这类字，词不该把字全挤掉。 */
        auto v = T9Query(e, "7464", 10);
        Check(v.size() == 10, "7464 取满 10 条", Dump(v));
        int singles = 0;
        for (const auto& c : v) if (IsSingleChar(c.word)) ++singles;
        Check(singles >= 2, "7464 整串单音节：常用字进前 10", Dump(v));
        Check(Find(v, "平") >= 0 || Find(v, "请") >= 0 || Find(v, "清") >= 0,
              "7464 含 平/请/清", Dump(v));
        bool len_ok = true;
        for (const auto& c : v) if (c.pinyin_len != 4) len_ok = false;
        Check(len_ok, "7464 候选 pinyin_len 都是 4（一次吃整串）", Dump(v));
    }
    {
        /* 94664486 = zhong|guo，两音节说明用户要的是词，中国必须第一 */
        auto v = T9Query(e, "94664486", 8);
        Check(First(v) == "中国", "94664486 首位=中国", Dump(v));
        Check(Find(v, "中国人") > 0, "94664486 带出 中国人", Dump(v));
    }
    {
        /* 7426 同时是 qian / pian / shan / shao，四种读法都要在：
           只认一种的话，想打"少"的人永远选不到。 */
        auto v = T9Query(e, "7426", 8);
        Check(Find(v, "钱") >= 0 || Find(v, "前") >= 0, "7426 含 qian 系", Dump(v));
        Check(Find(v, "片") >= 0 || Find(v, "篇") >= 0, "7426 含 pian 系", Dump(v));
        Check(Find(v, "少") >= 0 || Find(v, "山") >= 0,
              "7426 含 shao/shan 系", Dump(v));
    }
    {
        /* 只按一个键时切不出音节（拼音单字母只有 a/e/o），
           要退化成"敲了一个字母"的单字母预测 */
        auto v = T9Query(e, "7", 8);
        Check(!v.empty(), "单键 7 走字母预测", Dump(v));
        Check(Find(v, "是") >= 0 || Find(v, "说") >= 0,
              "单键 7 出 s 系高频字", Dump(v));
    }
    {
        Check(T9Query(e, "746a", 8).empty(), "含字母 746a 返回 0");
        Check(T9Query(e, "1", 8).empty(), "键 1 不是字母键，返回 0");
        Check(T9Query(e, "0", 8).empty(), "键 0 不是字母键，返回 0");
        Check(T9Query(e, "", 8).empty(), "空串返回 0");
        Check(T9Query(e, "7464444444444444444444444", 8).empty(),
              "超过 24 位返回 0");
    }
}

static void TestT9Learn(const std::string& data, const std::string& dir) {
    Section("九宫格学词：记数字键，重打置顶");

    const std::string up = dir + "/user_t9.txt";
    std::remove(up.c_str());
    std::remove((dir + "/user_t9.dat").c_str());

    {
        Eng eng(data, up);
        if (!eng.ok()) { Check(false, "打开九宫格学词引擎", ""); return; }
        auto before = T9Query(eng.e, "7464486", 8);
        Check(First(before) == "苹果", "学词前 7464486 首位=苹果（词频）",
              Dump(before));
        Check(Find(before, "苹果醋") > 0, "学词前 苹果醋 在后面", Dump(before));

        /* 九宫格的键就是用户按下的整串数字，选中的映射是强证据：
           全键盘要选两次才置顶，这里一次就该升上去。 */
        ime_learn(eng.e, "7464486", "苹果醋", 1.0f);
        auto after = T9Query(eng.e, "7464486", 8);
        Check(First(after) == "苹果醋", "学一次后 7464486 首位=苹果醋",
              Dump(after));

        /* 数字键必须落在各自的分支：学 7464486 不能污染其他数字串 */
        auto other = T9Query(eng.e, "94664486", 8);
        Check(First(other) == "中国" && Find(other, "苹果醋") < 0,
              "学 7464486 不污染 94664486（首位仍=中国）", Dump(other));
        auto pref = T9Query(eng.e, "7464", 8);
        Check(Find(pref, "苹果醋") < 0, "短数字键 7464 不会带出 7464486 的词",
              Dump(pref));

        /* 再学另一个数字键，两边互不干扰 */
        ime_learn(eng.e, "7426", "偏爱者", 1.0f);
        auto again = T9Query(eng.e, "7464486", 8);
        Check(First(again) == "苹果醋", "再学 7426 后 7464486 仍首位=苹果醋",
              Dump(again));
        auto p2 = T9Query(eng.e, "7426", 8);
        Check(First(p2) == "偏爱者", "7426 首位=偏爱者", Dump(p2));

        /* 防呆：非法键（没有可编码字符）不能写到根节点上污染全库 */
        ime_learn(eng.e, "!!!", "脏数据", 1.0f);
        auto clean = T9Query(eng.e, "94664486", 8);
        Check(First(clean) == "中国" && Find(clean, "脏数据") < 0,
              "非法键学词不污染数字串", Dump(clean));
    }
    {
        /* 数字键学词也要落盘：重开引擎仍置顶。用户在词库里的键是 "7464486"，
           读的时候必须绕开"只认真拼音键"的校验，否则写了也读不回来。 */
        Eng eng(data, up);
        if (!eng.ok()) { Check(false, "重开九宫格学词引擎", ""); return; }
        auto v = T9Query(eng.e, "7464486", 8);
        Check(First(v) == "苹果醋", "重启后 苹果醋 仍置顶", Dump(v));
        auto v2 = T9Query(eng.e, "94664486", 8);
        Check(First(v2) == "中国" && Find(v2, "苹果醋") < 0,
              "重启后数字键仍互不污染", Dump(v2));
        auto v3 = T9Query(eng.e, "7426", 8);
        Check(First(v3) == "偏爱者", "重启后 7426 仍首位=偏爱者", Dump(v3));
    }
}

static void TestRanking(ImeEngine* e) {
    Section("排序：权重降序 / 精确优先 / 分层 / 稳定性");

    {
        auto v = Exact(e, "de", 8);
        Check(First(v) == "的", "exact de 首位=的", Dump(v));
        bool desc = true;
        for (size_t i = 1; i < v.size(); ++i) {
            if (v[i].weight > v[i - 1].weight + 1e-4f) desc = false;
        }
        Check(desc, "exact de 权重非递增", Dump(v));
        Check(!v.empty() && v[0].is_user == 0, "新词库 exact 候选 is_user=0");
    }
    {
        auto ex = Exact(e, "zhong", 6);
        auto pre = Prefix(e, "zhong", 32);
        Check(First(pre) == "中", "prefix zhong 首位=中（完全匹配优先）", Dump(pre));
        int missing = 0;
        for (const auto& c : ex) {
            if (Find(pre, c.word) < 0) ++missing;
        }
        Check(missing == 0, "prefix 结果覆盖全部 exact 候选",
              "缺 " + std::to_string(missing) + " 条");
    }
    {
        auto ex = Exact(e, "kaifa", 16);
        auto pre = Prefix(e, "kaifa", 16);
        Check(Find(ex, "开发者") < 0, "exact kaifa 不含前缀扩展词 开发者", Dump(ex));
        const int i_dev = Find(pre, "开发者");
        const int i_word = Find(pre, "开发");
        Check(i_word == 0 && i_dev > i_word,
              "prefix kaifa 开发 排在 开发者 之前", Dump(pre));
    }
    {
        auto v = Phrase(e, "zhongguorenmin", 24);
        const int i4 = Find(v, "中国人民");
        const int i3 = Find(v, "中国人");
        const int i2 = Find(v, "中国");
        const int i1 = Find(v, "中");
        Check(i4 == 0, "phrase zhongguorenmin 首位=中国人民", Dump(v));
        Check(i3 >= 0 && i2 >= 0 && i1 >= 0 && i4 < i3 && i3 < i2 && i2 < i1,
              "分层：4 字 > 3 字 > 2 字 > 单字", Dump(v));
        std::set<std::string> seen;
        bool dup = false;
        for (const auto& c : v) {
            if (!seen.insert(c.word).second) dup = true;
        }
        Check(!dup, "phrase 结果没有重复词", Dump(v));
        bool in_range = true;
        for (const auto& c : v) {
            if (c.pinyin_len > 14 || c.pinyin_len < -14) in_range = false;
        }
        Check(in_range, "phrase pinyin_len 不超过输入长度", Dump(v));
    }
    {
        auto v = Phrase(e, "pengyou");
        const int i_word = Find(v, "朋游");
        const int i_single = Find(v, "碰");
        Check(First(v) == "朋友", "phrase pengyou 首位=朋友", Dump(v));
        Check(i_word >= 0 && i_single >= 0 && i_word < i_single,
              "双字词排在单字之前", Dump(v));
        Check(!v.empty() && v[0].pinyin_len == 7, "朋友 消耗全部 7 个字母");
        if (i_single >= 0) {
            Check(v[(size_t)i_single].pinyin_len == 4, "碰 只消耗 peng 的 4 个字母");
        }
    }
    {
        auto v = Phrase(e, "jintiantianqi");
        Check(First(v) == "今天天气", "phrase jintiantianqi 首位=今天天气", Dump(v));
        Check(!v.empty() && v[0].pinyin_len == 13, "今天天气 消耗全部 13 个字母");
        const int i_word = Find(v, "今天");
        const int i_single = Find(v, "进");
        Check(i_word >= 0 && i_single >= 0 && i_word < i_single,
              "今天 排在单字之前", Dump(v));
    }
    {
        auto a = Phrase(e, "zhongguo", 12);
        auto b = Phrase(e, "zhongguo", 12);
        Check(Dump(a, 12) == Dump(b, 12), "同一输入两次查询顺序一致",
              Dump(a, 12) + " vs " + Dump(b, 12));
    }
    {
        auto v = Sentence(e, "jintiantianqi", 2);
        Check(!v.empty() && std::strcmp(v[0].word, "今天天气") == 0,
              "sentence jintiantianqi 首位=今天天气", Dump(v, 2));
        if (v.size() >= 2) {
            Check(v[1].weight <= v[0].weight + 1e-4f,
                  "sentence 结果权重非递增", Dump(v, 2));
        }
    }
}

/* ------------------------------------------------------------------ */
/* 11. 学词置顶 / 用户 bigram 上下文                                   */
/* ------------------------------------------------------------------ */

static void TestLearnBoost(const std::string& data, const std::string& dir) {
    Section("排序：选两次才置顶（一次误选不能永久钉死）");

    const std::string up = dir + "/user_rank.txt";
    std::remove(up.c_str());
    std::remove((dir + "/user_rank.dat").c_str());

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "打开学词排序引擎", ""); return; }

    auto before = Phrase(eng.e, "pengyou", 6);
    Check(First(before) == "朋友", "学词前 pengyou 首位=朋友", Dump(before));
    Check(Find(before, "鹏游") > 0, "学词前 鹏游 不是首位", Dump(before));

    /* 只选一次：进候选、带 is_user，但权重是"中频词"级别，不压常见词。
       原来 count=1 就给 100000，一次手滑（rmjfj → 人们解放军）就永久置顶，
       只能手动清词库；现在第一次只是温和加成。 */
    ime_learn(eng.e, "pengyou", "鹏游", 1.0f);
    auto once = Phrase(eng.e, "pengyou", 6);
    const int oi = Find(once, "鹏游");
    Check(oi >= 0, "学一次 鹏游 进了候选", Dump(once));
    Check(oi >= 0 && once[(size_t)oi].is_user == 1, "学一次 is_user=1",
          Dump(once));
    Check(oi >= 0 && once[(size_t)oi].weight < 100000.0f,
          "学一次不给置顶常数（< 100000）",
          oi >= 0 ? std::to_string(once[(size_t)oi].weight) : "候选里没有");
    Check(oi >= 0 && once[(size_t)oi].weight > 10100.0f,
          "学一次仍然高于生僻词（> 10100）",
          oi >= 0 ? std::to_string(once[(size_t)oi].weight) : "候选里没有");

    /* 上面这一屏它可能因为"最近上屏 +0.35"排第一，那不是权重赢了：
       换一个引擎实例（recent 清空）才能看出权重的真实位置。 */
    {
        Eng fresh(data, up);
        if (fresh.ok()) {
            auto reloaded_once = Phrase(fresh.e, "pengyou", 6);
            Check(First(reloaded_once) == "朋友",
                  "只选过一次：重开引擎后 朋友 仍是首位（没被钉死）",
                  Dump(reloaded_once));
            Check(Find(reloaded_once, "鹏游") > 0,
                  "只选过一次：鹏游 仍在候选里", Dump(reloaded_once));
        } else {
            Check(false, "重开引擎（只学一次）", "");
        }
    }

    /* 再选一次：count=2，这才算常用，给置顶常数 */
    ime_learn(eng.e, "pengyou", "鹏游", 1.0f);
    auto twice = Phrase(eng.e, "pengyou", 6);
    Check(First(twice) == "鹏游", "学两次 鹏游 置顶", Dump(twice));
    Check(!twice.empty() && twice[0].weight >= 100000.0f,
          "第二次起给置顶常数（>=100000）",
          twice.empty() ? "" : std::to_string(twice[0].weight));

    /* 学词要落盘：换一个引擎实例仍应置顶。这条同时守住「计数不能只留在
       内存」—— 原来同一个词第二次 Add 不写 WAL，重开引擎 count 退回 1，
       置顶就丢了。 */
    Eng again(data, up);
    if (again.ok()) {
        auto reloaded = Phrase(again.e, "pengyou", 6);
        Check(First(reloaded) == "鹏游", "重开引擎后仍然置顶（次数已落盘）",
              Dump(reloaded));
    } else {
        Check(false, "重新打开学词后的用户库", "");
    }
}

static void TestContextRank(const std::string& data, const std::string& dir) {
    Section("排序：用户 bigram 上下文加分（不改权重、不学词）");

    const std::string ctx = dir + "/ctx";
    MAKE_DIR(ctx.c_str());
    const std::string up = ctx + "/user.txt";
    std::remove(up.c_str());
    std::remove((ctx + "/user.dat").c_str());
    std::remove((ctx + "/bigram.txt").c_str());

    {
        Eng eng(data, up);
        if (!eng.ok()) { Check(false, "打开上下文测试引擎", ""); return; }
        /* 非法拼音只写 bigram、不写用户词库：
           我 → 朋游 是目标搭配；朋游 → 我 把 last_word 拉回「我」。
           这里学两次：新语料 bigram 里有「我→朋友」这个强搭配（0.65），
           只学一次的用户搭配（1.2*log10(2)=0.36）压不过它——这正是设计
           想要的（手滑一次不钉死），所以要让用户搭配胜出就得学两次。 */
        ime_learn(eng.e, "wo", "我", 1.0f);
        ime_learn(eng.e, "zzz", "朋游", 1.0f);
        ime_learn(eng.e, "zzzz", "我", 1.0f);
        ime_learn(eng.e, "zzz", "朋游", 1.0f);
        ime_learn(eng.e, "zzzz", "我", 1.0f);
    }

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "重开上下文测试引擎", ""); return; }

    auto before = Phrase(eng.e, "pengyou", 6);
    Check(First(before) == "朋友", "有 bigram 但没有 last_word 时仍按词频", Dump(before));

    /* 把 last_word 设回「我」，朋游 应靠 我→朋游 翻到首位 */
    ime_learn(eng.e, "zzzz", "我", 1.0f);
    auto after = Phrase(eng.e, "pengyou", 6);
    const int i = Find(after, "朋游");
    Check(i == 0, "bigram 我→朋游 把 朋游 顶到首位", Dump(after));
    if (i >= 0) {
        Check(after[(size_t)i].is_user == 0, "朋游 没有进用户词库（只靠上下文）");
        Check(after[(size_t)i].weight < 20000.0f,
              "上下文加分不改写候选权重", std::to_string(after[(size_t)i].weight));
    }

    /* 单字母预测：只敲一个字母时，按上文 bigram 预测带该声母的词。
       此时 last_word=我，「m」应优先 们/没/吗，而不是纯词频的 模式。 */
    {
        auto m = Unified(eng.e, "m", 8);
        Check(!m.empty(), "单字母 m 有候选", Dump(m, 8));
        const int im = Find(m, "们");
        const int ip = Find(m, "模式");
        Check(im >= 0 && (ip < 0 || im < ip),
              "单字母 m 按上文「我」优先 们 而非 模式", Dump(m, 8));
    }
}

/* 单字母预测不许被学过的长词劫持。

   用户反馈：学完 dongsitong→董思佟 之后，只打一个 d，首位变成「董」和
   「董思佟」，把「的/地/得」全压到后面；而且重选多少次「的」都翻不了身。
   原因是单字母预测直接拿 ime_query(PREFIX) 的结果，里面混进了用户词——
   用户词权重按完整拼音键累计（选两次就 10 万+），放到一字母上就是绝对霸权。

   现在的规矩：单字母池只取词典（单字按音节逐个取，多字词取前缀里非用户的
   高频词），单字整体排在词前面。这条用例把这套行为钉住。 */
static void TestLetterPredictNoUserWord(const std::string& data, const std::string& dir) {
    Section("单字母预测：学过的长词 / 单字不许霸榜");

    const std::string c = dir + "/letter_user";
    MAKE_DIR(c.c_str());
    const std::string up = c + "/user.txt";
    std::remove(up.c_str());
    std::remove((c + "/user.dat").c_str());
    std::remove((c + "/bigram.txt").c_str());

    {
        Eng eng(data, up);
        if (!eng.ok()) { Check(false, "打开单字母测试引擎", ""); return; }
        /* 累积成词链会同时学「董」和整词，与用户的实际积累一致 */
        ime_learn(eng.e, "dong", "董", 2.0f);
        ime_learn(eng.e, "sitong", "思佟", 2.0f);
        ime_learn(eng.e, "dongsitong", "董思佟", 2.0f);
        auto learned = Unified(eng.e, "dongsitong", 4);
        Check(First(learned) == "董思佟", "整词学习本身仍置顶", Dump(learned));
    }

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "重开单字母测试引擎", ""); return; }

    auto d = Unified(eng.e, "d", 12);
    Check(!d.empty(), "单字母 d 有候选", Dump(d));
    Check(First(d) != "董", "学词后 d 首位不能是「董」", Dump(d));
    Check(Find(d, "董思佟") < 0, "单字母 d 不出现多字用户词「董思佟」", Dump(d));
    const int ide = Find(d, "的");
    Check(ide >= 0, "d 的候选里有常用字「的」", Dump(d));
    Check(ide >= 0 && ide < 3, "「的」排在 d 的前三", Dump(d));

    /* 多字词不该整批消失：字后面还要有词可选 */
    bool has_word = false;
    for (const auto& c2 : d) {
        if (CountChars(c2.word) > 1) { has_word = true; break; }
    }
    Check(has_word || (int)d.size() >= 9, "d 的下翻仍能看到多字词", Dump(d));

    /* 用户把这个音节的常用字选了很多遍，单字母排序也不能被它带偏 */
    ime_learn(eng.e, "de", "的", 2.0f);
    ime_learn(eng.e, "de", "的", 1.0f);
    auto d2 = Unified(eng.e, "d", 12);
    Check(First(d2) != "董" && Find(d2, "董思佟") < 0,
          "重选「的」多次后 d 仍不出「董」", Dump(d2));
    auto de = Phrase(eng.e, "de", 6);
    Check(First(de) == "的", "de 本身仍按学习结果置顶「的」", Dump(de));

    {
        Eng eng2(data, up);
        if (eng2.ok()) {
            auto d3 = Unified(eng2.e, "d", 12);
            Check(First(d3) != "董" && Find(d3, "董思佟") < 0,
                  "重启后单字母 d 依旧不受用户词影响", Dump(d3));
        } else {
            Check(false, "再次重开单字母测试引擎", "");
        }
    }
}

/* ------------------------------------------------------------------ */
/* 12. 声母整句学词                                                     */
/* ------------------------------------------------------------------ */

/* 词级 bigram 自举：构建期从开源语料统计的 word_bigram.bin 应该在
   没学任何词的情况下就把"zgrm"解成"中国人民"（基线是"中国人们"）。
   全拼整句同样走 ContextBonus，不能被带偏。 */
static void TestWordBigram(const std::string& data, const std::string& dir) {
    Section("词级 bigram 自举（word_bigram.bin）");

    const std::string blob = ReadAll(data + "/word_bigram.bin");
    Check(blob.size() > 12 && blob.compare(0, 4, "WDBG") == 0,
          "word_bigram.bin 存在且文件头为 WDBG",
          blob.empty() ? "文件缺失" : "");

    const std::string tri = ReadAll(data + "/word_trigram.bin");
    Check(tri.size() > 12 && tri.compare(0, 4, "WDTG") == 0,
          "word_trigram.bin 存在且文件头为 WDTG",
          tri.empty() ? "文件缺失" : "");

    const std::string uni = ReadAll(data + "/word_unigram.bin");
    Check(uni.size() > 12 && uni.compare(0, 4, "WUNI") == 0,
          "word_unigram.bin 存在且文件头为 WUNI",
          uni.empty() ? "文件缺失" : "");

    const std::string ctx = dir + "/word_bigram";
    MAKE_DIR(ctx.c_str());
    const std::string up = ctx + "/user.txt";
    std::remove(up.c_str());
    std::remove((ctx + "/user.dat").c_str());
    std::remove((ctx + "/bigram.txt").c_str());

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "打开词级 bigram 测试引擎", ""); return; }

    /* 整句解码上限从 32 字母放宽到 64：超过 32 字母仍要出整句 */
    {
        const char* long_py =
            "womenmingtianxiawusandiankaihuiwomenmingtianxiawusandiankaihui";
        Check(std::strlen(long_py) > 32 && std::strlen(long_py) <= 64,
              "长句测试输入落在 33~64 字母区间",
              std::to_string(std::strlen(long_py)));
        auto v = Sentence(eng.e, long_py);
        Check(!v.empty(), "64 字母上限：长整句能解码", Dump(v, 2));
    }

    auto zgrm = AbbrevSentence(eng.e, "zgrm", 4);
    Check(Find(zgrm, "中国人民") == 0,
          "zgrm 未学词时首位=中国人民（语料搭配）", Dump(zgrm, 4));

    auto full = Sentence(eng.e, "zhongguorenmin", 4);
    Check(Find(full, "中国人民") == 0,
          "全拼整句不受影响：zhongguorenmin → 中国人民", Dump(full, 4));
}

/* 词典 v3 格式头：确保仓库里发的是紧凑布局，防止重建时漏改某个工具退回旧格式。 */
static void TestDataFormat(const std::string& data) {
    Section("词典 v3 文件头");
    auto u32 = [](const std::string& s, size_t off) -> uint32_t {
        if (s.size() < off + 4) return 0;
        uint32_t v = 0;
        std::memcpy(&v, s.data() + off, 4);
        return v;
    };
    const std::string fst = ReadAll(data + "/base.fst");
    Check(u32(fst, 0) == 0x46454D49u && u32(fst, 4) == 3u,
          "base.fst 为 IMEF v3", fst.size() < 8 ? "文件缺失" : std::to_string(u32(fst, 4)));
    const std::string keys = ReadAll(data + "/keys.bin");
    Check(u32(keys, 0) == 0x59454B49u && u32(keys, 4) == 3u,
          "keys.bin 为 IKEY v3", keys.size() < 8 ? "文件缺失" : std::to_string(u32(keys, 4)));
    const std::string cand = ReadAll(data + "/candidates.bin");
    Check(u32(cand, 0) == 0x334E4143u, "candidates.bin 为 CAN3",
          cand.size() < 4 ? "文件缺失" : "");
    const std::string abbr = ReadAll(data + "/abbrev.bin");
    Check(u32(abbr, 0) == 0x33424241u, "abbrev.bin 为 ABB3",
          abbr.size() < 4 ? "文件缺失" : "");
    const std::string wb = ReadAll(data + "/word_bigram.bin");
    Check(u32(wb, 0) == 0x47424457u && u32(wb, 4) == 2u,
          "word_bigram.bin 为 WDBG v2",
          wb.size() < 8 ? "文件缺失" : std::to_string(u32(wb, 4)));
    const std::string wt = ReadAll(data + "/word_trigram.bin");
    Check(u32(wt, 0) == 0x47544457u && u32(wt, 4) == 2u,
          "word_trigram.bin 为 WDTG v2",
          wt.size() < 8 ? "文件缺失" : std::to_string(u32(wt, 4)));
}

/* 统一入口的合并顺序：整串被一个词吃完时，词组候选必须排在整句拼接串前面。
   外壳现在只调 ime_query_unified，所以顺序断言必须打在 unified 上。
   曾经只测 Phrase，结果 unified 无条件先塞整句，lajixiang 的首位被
   垃圾+想 这种临时拼接顶掉，「垃圾箱」掉到第 5 —— 测试全绿但用户是错的。 */
static void TestUnifiedOrder(ImeEngine* e) {
    Section("统一入口顺序（整词覆盖优先于整句拼接）");

    {
        auto v = Unified(e, "lajixiang", 12);
        const int i_whole = Find(v, "垃圾箱");
        const int i_splice = Find(v, "垃圾想");
        Check(i_whole == 0, "unified lajixiang 首位=垃圾箱", Dump(v, 12));
        Check(i_splice < 0 || i_whole < i_splice,
              "unified lajixiang 整词排在拼接串之前", Dump(v, 12));
        Check(Find(v, "垃圾") >= 0, "unified lajixiang 仍含 垃圾", Dump(v, 12));
    }
    {
        auto v = Unified(e, "rmjfj", 12);
        Check(First(v) == "人民解放军", "unified rmjfj 首位=人民解放军", Dump(v, 12));
        Check(Find(v, "人们解放军") < 0, "unified rmjfj 无拼接的 人们解放军",
              Dump(v, 12));
    }
    {
        /* 反向守卫：整串没有被一个词吃完，声母整句必须还能置顶 */
        auto v = Unified(e, "yingwd", 12);
        Check(First(v) == "英伟达", "unified yingwd 首位=英伟达", Dump(v, 12));
    }
    {
        /* 拼错兜底：整串音节都合法但漏打一个字母时，纠错词要排在整句怪词前面。
           fenghangling 是 fenghuangling 漏了 u，凤凰岭必须排第一。 */
        auto v = Unified(e, "fenghangling", 12);
        Check(First(v) == "凤凰岭", "unified fenghangling 首位=凤凰岭", Dump(v, 12));
    }
    {
        /* 模糊纠正按新规则（无整词完美匹配就前置）排在最前，
           但精确全拼拼出的句子必须仍留在候选里。bizhiqian = 比+之前。 */
        auto v = Unified(e, "bizhiqian", 12);
        Check(Find(v, "比之前") >= 0, "unified bizhiqian 精确句仍在候选中", Dump(v, 5));
    }
    {
        /* 四段全拼同样适用：勉强能用 是完整句子，纠正词不许插队 */
        auto v = Unified(e, "mianqiangnengyong", 12);
        Check(Find(v, "勉强能用") >= 0,
              "unified mianqiangnengyong 整句仍在候选中", Dump(v, 5));
    }
    {
        /* 反向守卫：带缩写尾巴的混打不是打错，纠错（测试）不许抢测试用例的位置 */
        auto v = Unified(e, "ceshyl", 8);
        Check(First(v) == "测试用例", "unified ceshyl 首位=测试用例", Dump(v, 8));
    }
    {
        auto v = Unified(e, "pingpq", 12);
        Check(First(v) == "乒乓球", "unified pingpq 首位=乒乓球", Dump(v, 12));
    }
    {
        auto v = Unified(e, "zhrmghg", 12);
        Check(First(v) == "中华人民共和国", "unified zhrmghg 首位=中华人民共和国",
              Dump(v, 12));
    }
    {
        auto v = Unified(e, "neng", 12);
        Check(v.size() == 1 && First(v) == "能", "unified neng 只出 能", Dump(v, 12));
    }
    {
        auto v = Unified(e, "nihao", 12);
        Check(First(v) == "你好", "unified nihao 首位=你好", Dump(v, 12));
    }
    {
        /* 没有整词命中的多段输入，整句备选不能被压没 */
        auto v = Unified(e, "nhma", 12);
        Check(v.size() >= 2, "unified nhma 仍给多段备选", Dump(v, 12));
    }
}

static void TestAbbrevSentenceLearn(const std::string& data,
                                    const std::string& dir) {
    Section("声母整句学词：逐词 bigram + 整句置顶");

    const std::string ctx = dir + "/abbrev_learn";
    MAKE_DIR(ctx.c_str());
    const std::string up = ctx + "/user.txt";
    const std::string bi = ctx + "/bigram.txt";
    std::remove(up.c_str());
    std::remove((ctx + "/user.dat").c_str());
    std::remove(bi.c_str());

    {
        Eng eng(data, up);
        if (!eng.ok()) { Check(false, "打开声母整句学词引擎", ""); return; }
        auto before = AbbrevSentence(eng.e, "zgrm", 4);
        Check(Find(before, "中国人民") == 0,
              "未学词时词级 bigram 已让 中国人民 居首", Dump(before, 4));

        ime_learn_abbrev_sentence(eng.e, "zgrm", "中国人民", 1.0f);
        auto after = AbbrevSentence(eng.e, "zgrm", 4);
        Check(Find(after, "中国人民") == 0,
              "学之后 中国人民 置顶", Dump(after, 4));
    }

    Check(FileHasLine(up, "zgrm\t中国人民"),
          "整句以声母串为键写入用户词库");
    Check(FileHasLine(bi, "中国\t人民\t"),
          "整句按词序列写入 bigram（中国→人民）");

    {
        Eng eng(data, up);
        if (eng.ok()) {
            auto again = AbbrevSentence(eng.e, "zgrm", 4);
            Check(Find(again, "中国人民") == 0,
                  "重开引擎后仍然置顶（已落盘）", Dump(again, 4));
        } else {
            Check(false, "重新打开声母整句用户库", "");
        }
    }

    /* 用户用全拼/混打选过一次词组，下次打简拼也要能出：
       dabaosc → 打包上传 学完后，dbsc 应直接出 打包上传。
       这条守住「学词要连带记缩写键」——否则 dbsc 会被 带病上场 这类
       低频整词占据，用户永远打不出自己要的词。 */
    {
        Eng eng(data, up);
        if (eng.ok()) {
            ime_learn_abbrev_sentence(eng.e, "dabaosc", "打包上传", 1.0f);
            auto v = Unified(eng.e, "dbsc", 6);
            Check(!v.empty() && std::strcmp(v[0].word, "打包上传") == 0,
                  "学过 dabaosc 后 dbsc 首位=打包上传（缩写键一起学）",
                  Dump(v, 5));
        } else {
            Check(false, "打开缩写键学词引擎", "");
        }
    }

    /* 旧默认词被历史选择钉死时，用户改选新词必须真的换过来：
       dbsc 选过 20 次 带病上场（置顶档），再选一次 打包上传，
       之后 dbsc 首位必须是 打包上传（旧词降级、保留可改选）。
       用户原话：「我经常写打包上传，为什么我输入 dbsc 出不来」。 */
    {
        Eng eng(data, up);
        if (eng.ok()) {
            for (int i = 0; i < 20; ++i)
                ime_learn_abbrev_sentence(eng.e, "dbsc", "带病上场", 1.0f);
            ime_learn_abbrev_sentence(eng.e, "dabaosc", "打包上传", 1.0f);
            auto v = Unified(eng.e, "dbsc", 6);
            Check(!v.empty() && std::strcmp(v[0].word, "打包上传") == 0,
                  "改选后 dbsc 首位=打包上传（旧默认词降级）", Dump(v, 5));
            Check(Find(v, "带病上场") > 0, "旧默认词仍保留为备选", Dump(v, 5));
            /* 用户反馈：学完 打包上传 后 dbsc 只剩 2 条，另一个词被"冲掉"。
               整词路径都是词库里的真实词条，不能按句子的 margin 裁掉。 */
            Check(Find(v, "东北酸菜") > 0,
                  "同键其它真实词不被挤出候选窗", Dump(v, 5));
        } else {
            Check(false, "打开改选降级引擎", "");
        }
    }

    /* 完整全拼选词后，词频要落到全拼键下（不能只记声母键）：
       nihao → 你好 之前只记 nh，下次全拼 nihao 走全拼查询查不到用户词，
       用户词频对全拼输入整个失效——「全拼选过的词下次还要重新选」。 */
    {
        Eng eng(data, up);
        if (eng.ok()) {
            ime_learn_abbrev_sentence(eng.e, "nihao", "你好", 1.0f);
            ime_learn_abbrev_sentence(eng.e, "nihao", "你好", 1.0f);
            auto v = Unified(eng.e, "nihao", 6);
            Check(!v.empty() && std::strcmp(v[0].word, "你好") == 0
                    && v[0].is_user == 1,
                  "全拼 nihao 选两次后 你好 置顶（记全拼键）", Dump(v, 5));
            Check(FileHasLine(up, "nihao\t你好"),
                  "全拼词以全拼为键写入用户词库");
            /* 缩写键也照常记：nh 仍能打出 你好，不因这次改动退化 */
            auto a = AbbrevSentence(eng.e, "nh", 4);
            Check(Find(a, "你好") >= 0, "nh 缩写键仍出 你好", Dump(a, 4));
        } else {
            Check(false, "打开全拼学词引擎", "");
        }
    }
}

/* 三字人名的自动成词链：逐字选「董」+「思」+「佟」必须把整词
   dongsitong→董思佟 记下来。旧版只学相邻两字（dongsi→董思、sitong→思佟），
   三字名永远学不进去；用户反馈第一次选完下次候选只有「董思」。 */
static void TestCumulativeNameLearn(const std::string& data,
                                    const std::string& dir) {
    Section("自动成词积累链（dongsitong → 董思佟）");

    const std::string ctx = dir + "/name_chain";
    MAKE_DIR(ctx.c_str());
    const std::string up = ctx + "/user.txt";
    std::remove(up.c_str());
    std::remove((ctx + "/user.dat").c_str());

    {
        Eng eng(data, up);
        if (!eng.ok()) { Check(false, "打开三字名学词引擎", ""); return; }
        /* 外壳（Android/Windows/Linux）逐次上屏时会同时学单段和累积段 */
        ime_learn(eng.e, "dong", "董", 1.0f);
        ime_learn(eng.e, "dongsi", "董思", 1.0f);
        ime_learn(eng.e, "tong", "佟", 1.0f);
        ime_learn(eng.e, "dongsitong", "董思佟", 1.0f);
        auto v = Unified(eng.e, "dongsitong", 12);
        Check(!v.empty() && First(v) == "董思佟",
              "累积选字后 dongsitong 首位=董思佟", Dump(v, 6));
    }
    Check(FileHasLine(up, "dongsitong\t董思佟"),
          "整词以完整全拼为键写入用户词库", "");

    {
        Eng eng(data, up);
        if (eng.ok()) {
            auto v = Unified(eng.e, "dongsitong", 12);
            Check(!v.empty() && First(v) == "董思佟",
                  "重开引擎后仍记住董思佟", Dump(v, 6));
            /* 全拼学到的词按声母也要能命中：用户反馈打 dst 出不来董思佟 */
            auto a = Unified(eng.e, "dst", 10);
            Check(!a.empty() && First(a) == "董思佟",
                  "声母 dst 首位也出董思佟", Dump(a, 6));
        } else {
            Check(false, "重开三字名用户库", "");
        }
    }

    /* 改选要能翻盘：旧同音词被选过两次（100000+）时，
       新词只选一次（10200+）原本永远排不上，必须把旧词降级。 */
    const std::string ctx2 = dir + "/name_conflict";
    MAKE_DIR(ctx2.c_str());
    const std::string up2 = ctx2 + "/user.txt";
    std::remove(up2.c_str());
    std::remove((ctx2 + "/user.dat").c_str());
    {
        Eng eng(data, up2);
        if (!eng.ok()) { Check(false, "打开改选引擎", ""); return; }
        ime_learn(eng.e, "dongsitong", "董思同", 1.0f);
        ime_learn(eng.e, "dongsitong", "董思同", 1.0f);
        ime_learn(eng.e, "dongsitong", "董思佟", 1.0f);
        auto v = Unified(eng.e, "dongsitong", 12);
        Check(!v.empty() && First(v) == "董思佟",
              "改选一次后 dongsitong 首位=董思佟（旧词降级）", Dump(v, 6));
        Check(Find(v, "董思同") > 0, "旧同音词保留为备选", Dump(v, 6));
    }
}

/* 统一会话：外壳只喂键，选词判据/学词/成词链全在 core。
 * 这条直接覆盖 Windows 曾经的 bug：「佟」吃完最后 4 个字母被误判成
 * 整句简拼，abbrev_hit=true 把累积链清掉，结果只记住「董思」。 */
static void TestSessionDecision(const std::string& data,
                                const std::string& dir) {
    Section("统一会话判据（core 集中，外壳零判断）");

    Check(ime_is_sentence_commit("佟", 4, 4) == 0,
          "最后一个单字不算整句提交（守卫）", "");
    Check(ime_is_sentence_commit("董思", 4, 10) == 0,
          "没吃完整串不算整句提交", "");
    Check(ime_is_sentence_commit("董思佟", 10, 10) == 1,
          "多字候选吃完整串算整句提交", "");
    Check(ime_is_sentence_commit("五", 1, 1) == 0,
          "wukai 的最后一个单字不算整句提交", "");
    Check(ime_is_sentence_commit("五开", 2, 2) == 1,
          "两字候选吃完整串算整句提交", "");

    const std::string ctx = dir + "/session_chain";
    MAKE_DIR(ctx.c_str());
    const std::string up = ctx + "/user.txt";
    std::remove(up.c_str());
    std::remove((ctx + "/user.dat").c_str());

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "打开统一会话引擎", ""); return; }

    ImeSession* s = ime_session_create(eng.e);
    auto pick = [&](const char* wanted) -> bool {
        ImeCandidate buf[256];
        const int n = ime_session_query(s, buf, 256);
        for (int i = 0; i < n; ++i) {
            if (std::string(buf[i].word) == wanted) {
                ImeSessionResult r;
                /* 最后一个字吃完拼音后 kind 会是 IME_SEL_COMMITTED，也算选中 */
                return ime_session_select(s, i, &r) != 0;
            }
        }
        return false;
    };

    ime_session_insert(s, "dongsitong");
    Check(pick("董"), "会话里能选到「董」", "");
    Check(std::string(ime_session_learn_chain_word(s)) == "董",
          "选完第一个字：成词链=董", ime_session_learn_chain_word(s));
    Check(pick("思"), "会话里能选到「思」", "");
    Check(std::string(ime_session_learn_chain_word(s)) == "董思",
          "选完第二个字：成词链=董思", ime_session_learn_chain_word(s));
    Check(pick("佟"), "会话里能选到「佟」", "");
    Check(FileHasLine(up, "dongsitong\t董思佟"),
          "逐字选完三字名：整词写进用户库", "");

    {
        auto v = Unified(eng.e, "dongsitong", 12);
        Check(!v.empty() && First(v) == "董思佟",
              "会话逐字学到的词首屏直出", Dump(v, 6));
    }

    /* 退格决策也归 core：组字中途撤销已选词，composition 结束后只删字 */
    ime_session_reset(s);
    ime_session_insert(s, "dongsi");
    Check(pick("董"), "退格用例：选到「董」", "");
    ImeBackspaceResult b;
    ime_session_backspace(s, &b);
    Check(b.kind == IME_BACK_UNDO_WORD && std::string(b.text) == "dongsi",
          "组字中途回退：撤销已选词并还原拼音", b.text);
    ime_session_backspace(s, &b);
    Check(b.kind == IME_BACK_DELETE_PINYIN,
          "再回退：普通删拼音字符", "");
    ime_session_close(s);
}

/* 后台快照查询（Android 异步线程用）：ime_session_query_state 与同步
   ime_session_query 结果必须一致，且不能修改会话状态；set_candidates
   装回会话后 select(index) 行为与同步路径一致。 */
static void TestSessionAsyncQuery(const std::string& data,
                                  const std::string& dir) {
    Section("会话快照查询与候选安装（后台线程接口）");

    const std::string ctx = dir + "/session_async";
    MAKE_DIR(ctx.c_str());
    const std::string up = ctx + "/user.txt";
    std::remove(up.c_str());
    std::remove((ctx + "/user.dat").c_str());

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "打开快照查询测试引擎", ""); return; }

    ImeSession* s = ime_session_create(eng.e);
    ImeCandidate a[64];
    ImeCandidate b[64];

    struct Case { const char* py; int mode; };
    const Case cases[] = {
        {"zhongguo", IME_SESSION_NORMAL},
        {"zh", IME_SESSION_NORMAL},
        {"nihao", IME_SESSION_NORMAL},
        {"zhong", IME_SESSION_CHAR},
        {"zongguo", IME_SESSION_FUZZY},
        {"7426", IME_SESSION_NORMAL},
    };
    for (const auto& c : cases) {
        ime_session_reset(s);
        ime_session_insert(s, c.py);
        ime_session_set_mode(s, c.mode);
        const int na = ime_session_query(s, a, 64);
        const int nb = ime_session_query_state(eng.e, c.py, c.mode, 64, b);
        bool same = (na == nb);
        for (int i = 0; same && i < na; ++i) {
            if (std::string(a[i].word) != std::string(b[i].word) ||
                a[i].pinyin_len != b[i].pinyin_len) {
                same = false;
            }
        }
        Check(same, std::string("快照查询与同步查询一致：") + c.py,
              std::string("sync=") + (na > 0 ? a[0].word : "(空)") +
              " state=" + (nb > 0 ? b[0].word : "(空)"));
        Check(std::string(ime_session_pinyin(s)) == c.py,
              "快照查询不修改会话拼音", ime_session_pinyin(s));
    }

    /* 快照查询不覆盖会话里已经装好的候选表 */
    ime_session_reset(s);
    ime_session_insert(s, "nihao");
    const int n1 = ime_session_query(s, a, 64);
    const std::string firstSync = n1 > 0 ? a[0].word : "";
    ime_session_query_state(eng.e, "zhongguo", IME_SESSION_NORMAL, 64, b);
    ImeSessionResult r;
    Check(ime_session_select(s, 0, &r) != 0 && std::string(r.text) == firstSync,
          "快照查询不覆盖会话已装好的候选表", r.text);

    /* set_candidates 装回后 select(index) 与同步路径一致 */
    ime_session_reset(s);
    ime_session_insert(s, "zhongguo");
    ime_session_set_candidates(s, nullptr, 0);
    Check(ime_session_select(s, 0, &r) == 0, "候选表清空后 select 无效", "");

    const int n = ime_session_query_state(eng.e, "zhongguo", IME_SESSION_NORMAL, 64, b);
    Check(n > 0, "快照查询 zhongguo 有结果", "");
    const std::string top = n > 0 ? b[0].word : "";
    ime_session_set_candidates(s, b, n);
    Check(ime_session_select(s, 0, &r) != 0 && std::string(r.text) == top,
          "set_candidates 后 select(0) 与快照首位一致", r.text);

    ime_session_close(s);
}

/* 候选脏数据闸门：词典副本被截断/读错位、或者历史脏条目，会产出「0js」
   「#js」这类跟拼音完全无关的拉丁串，权重还可能很大，直接抢到候选第一位
   （用户反馈：打 dongsitong 首位是 0js，董思佟被挤到第二）。统一查询出口
   必须挡住它们，同时不能误伤词典里真实的 ASCII 词条。
   英文词库 eng.bin 在场时契约收紧一档：纯小写 a-z 的英文词是合法候选
   （unified 6.5 步英文源，如 "js" → json），但带数字/符号/大写的脏串
   （0js、#js、JS 等）照挡。eng.bin 不在场时维持最严契约：纯字母输入
   不返回任何纯 ASCII 候选。 */
static void TestNoiseGate(const std::string& data, const std::string& dir) {
    Section("候选脏数据闸门（0js 类拉丁垃圾不出现在拼音候选里）");

    const std::string ctx = dir + "/noise_gate";
    MAKE_DIR(ctx.c_str());
    const std::string up = ctx + "/user.txt";
    std::remove(up.c_str());
    std::remove((ctx + "/user.dat").c_str());

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "打开脏数据闸门引擎", ""); return; }
    ime_learn(eng.e, "dongsitong", "董思佟", 1.0f);

    FILE* ep = fopen((data + "/eng.bin").c_str(), "rb");
    const bool eng_dict = ep != nullptr;
    if (ep) fclose(ep);

    const char* qs[] = {"dongsitong", "dst", "dapeng", "js", "htmljs", "dongsi"};
    for (const char* q : qs) {
        auto v = Unified(eng.e, q, 24);
        bool ascii = false;
        std::string ascii_txt;
        for (const auto& c : v) {
            bool pure = true;
            for (const unsigned char* p = (const unsigned char*)c.word; *p; ++p) {
                if (*p >= 0x80) { pure = false; break; }
            }
            if (!pure) continue;
            if (eng_dict) {
                /* 合法英文词（纯 a-z，英文词库的输出形态）放行；
                   夹数字/符号/大写的仍是脏数据 */
                bool word = *c.word != '\0';
                for (const char* p = c.word; *p; ++p) {
                    if (*p < 'a' || *p > 'z') { word = false; break; }
                }
                if (word) continue;
            }
            ascii = true;
            if (ascii_txt.size() < 24) { ascii_txt += " "; ascii_txt += c.word; }
        }
        Check(!ascii, std::string("纯字母输入的 ASCII 候选仅限英文词库词：") + q, ascii_txt);
    }

    auto v = Unified(eng.e, "dongsitong", 12);
    Check(!v.empty() && First(v) == "董思佟", "首位仍是董思佟", Dump(v, 6));

    /* 闸门不能误伤词典里真实的 ASCII 词条（androidjava → android/java） */
    auto a = Exact(eng.e, "androidjava");
    Check(Find(a, "android/java") >= 0, "词典 ASCII 词条仍可查", Dump(a, 4));
}

/* ------------------------------------------------------------------ */
/* 混拼用户词门槛：从纯声母输入学过的词，不能在更长的混拼输入上抢置顶。
   回归背景：打「kd」选过「看到」后学在 kd 键下，再打「kend」
   （ken+d 折出的混拼键也是 kd）曾让 看到 顶掉前缀补全的 肯定。 */

static void TestMixUserGate(const std::string& data, const std::string& dir) {
    Section("混拼用户词门槛（kd 学的看到不抢 kend 的置顶）");

    const std::string ctx = dir + "/mix_user_gate";
    MAKE_DIR(ctx.c_str());
    const std::string up = ctx + "/user.txt";
    std::remove(up.c_str());
    std::remove((ctx + "/user.dat").c_str());

    Eng eng(data, up);
    if (!eng.ok()) { Check(false, "打开混拼门槛引擎", ""); return; }

    /* 复现设备路径：kd 选 看到（整句简拼学习），dabsc 选 打包上传 */
    {
        ImeSession* s = ime_session_create(eng.e);
        if (!s) { Check(false, "创建混拼门槛会话", ""); return; }
        ime_session_insert(s, "kd");
        ImeCandidate c[64];
        int n = ime_session_query(s, c, 64);
        int idx = Find(std::vector<ImeCandidate>(c, c + n), "看到");
        Check(idx >= 0, "kd 候选里有 看到", "");
        if (idx >= 0) {
            ImeSessionResult r;
            std::memset(&r, 0, sizeof(r));
            ime_session_select(s, idx, &r);
            Check(r.sentence_learn == 1, "选 看到 走整句简拼学习", r.text);
        }
        ime_session_close(s);
    }
    {
        ImeSession* s = ime_session_create(eng.e);
        if (!s) { Check(false, "创建混拼门槛会话二", ""); return; }
        ime_session_insert(s, "dabsc");
        ImeCandidate c[64];
        int n = ime_session_query(s, c, 64);
        int idx = Find(std::vector<ImeCandidate>(c, c + n), "打包上传");
        Check(idx >= 0, "dabsc 候选里有 打包上传", "");
        if (idx >= 0) {
            ImeSessionResult r;
            std::memset(&r, 0, sizeof(r));
            ime_session_select(s, idx, &r);
            Check(std::strcmp(r.text, "打包上传") == 0, "打包上传 上屏", r.text);
        }
        ime_session_close(s);
    }

    /* 核心断言：kend 的词拼音校验（kandao 不以 ken 开头）必须挡住 看到，
       前缀补全的 肯定 保持第一 */
    auto v = Unified(eng.e, "kend", 12);
    Check(!v.empty() && First(v) == "肯定", "kend 首位是 肯定", Dump(v, 6));
    int ki = Find(v, "看到");
    Check(ki < 0 || ki >= 5, "看到 不抢 kend 前五位", Dump(v, 8));

    /* 合法置顶不受影响：kd 自己仍出 看到；dabsc 仍出 打包上传 */
    v = Unified(eng.e, "kd", 12);
    Check(!v.empty() && First(v) == "看到", "kd 首位仍是 看到", Dump(v, 6));
    v = Unified(eng.e, "dabsc", 12);
    Check(!v.empty() && First(v) == "打包上传", "dabsc 首位仍是 打包上传", Dump(v, 6));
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
    TestDataFormat(data);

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
        TestAbbrevSentence(eng.e);
        TestWholeWordOnly(eng.e);
        TestPolyphoneWhitelist(eng.e);
        TestUnifiedOrder(eng.e);
        TestUnified(eng.e);
        TestMixedCombinations(eng.e);
        TestEnglishMix(eng.e, data);
        TestSentence(eng.e);
        TestEmoji(eng.e);
        TestT9(eng.e);
        LearnAll(eng.e);
    }

    TestLearnWrite(user);
    TestJunkUserWords(data);

    {
        Eng eng(data, user);
        if (eng.ok()) TestLearnedRank(eng.e);
        else Check(false, "重新打开学词后的用户库", "");
    }

    TestLegacyFilter(data, user_dir);
    TestUserWordNotAbbrev(data, user_dir);

    {
        const std::string rank_user = user_dir + "/user_rank_api.txt";
        std::remove(rank_user.c_str());
        std::remove((user_dir + "/user_rank_api.dat").c_str());
        Eng eng(data, rank_user);
        if (eng.ok()) TestRanking(eng.e);
        else Check(false, "打开排序测试引擎", "");
    }
    TestLearnBoost(data, user_dir);
    TestT9Learn(data, user_dir);
    TestContextRank(data, user_dir);
    TestLetterPredictNoUserWord(data, user_dir);
    TestWordBigram(data, user_dir);
    TestAbbrevSentenceLearn(data, user_dir);
    TestCumulativeNameLearn(data, user_dir);
    TestSessionDecision(data, user_dir);
    TestSessionAsyncQuery(data, user_dir);
    TestNoiseGate(data, user_dir);
    TestMixUserGate(data, user_dir);

    {
        const std::string api_user = user_dir + "/user_api.txt";
        std::remove(api_user.c_str());
        std::remove((user_dir + "/user_api.dat").c_str());
        Eng eng(data, api_user);
        if (eng.ok()) TestApiContract(eng.e, data);
        else Check(false, "打开接口测试引擎", "");
    }

    std::printf("\n----------------------------------------\n");
    std::printf("通过 %d 条，失败 %d 条\n", g_pass, g_fail);
    if (g_fail == 0) std::printf("全部通过\n");
    return g_fail ? 1 : 0;
}

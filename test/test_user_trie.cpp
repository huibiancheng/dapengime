/* 用户词库 DAT 单元测试
 *   覆盖：基本读写、权重累加、前缀遍历、节点搬迁、快照往返、WAL 重放、
 *         大规模随机数据下的正确性与内存占用。
 *   用 g++ -std=c++17 -O2 -Icore/include test/test_user_trie.cpp \
 *            core/src/ime_user_trie.cpp -o build/test_user_trie.exe
 */

#include "ime_user_trie.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace ime;

static int g_fail = 0;

static void Check(bool ok, const char* what, const char* detail = "") {
    if (ok) {
        std::printf("  ok    %s\n", what);
    } else {
        std::printf("  FAIL  %s  %s\n", what, detail);
        ++g_fail;
    }
}

static float CountOf(const std::vector<UserHit>& hits, const std::string& word) {
    for (const auto& h : hits) {
        if (h.word == word) return h.count;
    }
    return -1.0f;
}

/* ------------------------------------------------------------------ */

static void TestBasics(const char* dat, const char* log) {
    std::printf("[基本读写]\n");
    std::remove(dat);
    std::remove(log);

    UserTrie t;
    t.Open(dat, log);

    t.Add("kaifa", "开发", 1.0f);
    t.Add("kaifa", "开发", 2.0f);
    t.Add("kaifa", "开法", 1.0f);

    std::vector<UserHit> hits;
    t.Exact("kaifa", hits);
    Check(hits.size() == 2, "同键两个候选");
    Check(CountOf(hits, "开发") == 3.0f, "开发 权重累加 = 3");
    Check(CountOf(hits, "开法") == 1.0f, "开法 权重 = 1");

    hits.clear();
    t.Exact("kaif", hits);
    Check(hits.empty(), "未完成的拼音查不到（精确查询）");

    hits.clear();
    t.Exact("nonexist", hits);
    Check(hits.empty(), "不存在的键返回空");

    t.Add("kai", "开", 5.0f);
    hits.clear();
    t.Exact("kai", hits);
    Check(hits.size() == 1 && CountOf(hits, "开") == 5.0f, "短键与长键共存");

    hits.clear();
    t.Exact("kaifa", hits);
    Check(hits.size() == 2, "短键插入后长键不受影响");
}

static void TestPrefix(const char* dat, const char* log) {
    std::printf("[前缀遍历]\n");
    std::remove(dat);
    std::remove(log);

    UserTrie t;
    t.Open(dat, log);
    t.Add("kaifa", "开发", 1.0f);
    t.Add("kaifazhe", "开发者", 1.0f);
    t.Add("kaifang", "开放", 1.0f);
    t.Add("kaishui", "开水", 1.0f);
    t.Add("kang", "康", 1.0f);

    std::vector<UserHit> hits;
    t.Prefix("kai", hits);
    Check(hits.size() == 4, "kai 前缀命中 4 个键");

    bool has_dev = false, has_devzhe = false, has_kf = false, has_ks = false;
    for (const auto& h : hits) {
        if (h.pinyin == "kaifa" && h.word == "开发") has_dev = true;
        if (h.pinyin == "kaifazhe" && h.word == "开发者") has_devzhe = true;
        if (h.pinyin == "kaifang" && h.word == "开放") has_kf = true;
        if (h.pinyin == "kaishui" && h.word == "开水") has_ks = true;
    }
    Check(has_dev && has_devzhe && has_kf && has_ks, "前缀结果带正确拼音与词");

    hits.clear();
    t.Prefix("kaif", hits);
    Check(hits.size() == 3, "kaif 前缀命中 3 个键（kaifa/kaifazhe/kaifang）");

    hits.clear();
    t.Prefix("zzz", hits);
    Check(hits.empty(), "无前缀命中返回空");

    hits.clear();
    t.Prefix("", hits);
    Check(hits.size() == 5, "空前缀遍历全库");
}

/* 数字键（九宫格）与非法键：各有独立分支，绝不落到根节点 u_[0] */
static void TestDigitKeysAndGuard(const char* dat, const char* log) {
    std::printf("[九宫格数字键与防呆]\n");
    std::remove(dat);
    std::remove(log);

    {
        UserTrie t;
        t.Open(dat, log);
        t.Add("7464486", "苹果醋", 1.0f);
        t.Add("7426", "偏爱", 2.0f);
        t.Add("94664486", "中国城", 1.0f);
        t.Add("pingguo", "苹果", 3.0f);

        std::vector<UserHit> hits;
        t.Exact("7464486", hits);
        Check(hits.size() == 1 && CountOf(hits, "苹果醋") == 1.0f,
              "数字键 7464486 精确命中 苹果醋");
        hits.clear();
        t.Exact("7426", hits);
        Check(hits.size() == 1 && CountOf(hits, "偏爱") == 2.0f,
              "数字键 7426 只命中自己的词");
        hits.clear();
        t.Exact("7464", hits);
        Check(hits.empty(), "短数字键 7464 不会带出别的数字键的词");
        hits.clear();
        t.Exact("94664486", hits);
        Check(hits.size() == 1 && CountOf(hits, "中国城") == 1.0f,
              "数字键 94664486 只命中自己的词");

        hits.clear();
        t.Prefix("7464", hits);
        Check(hits.size() == 1 && CountOf(hits, "苹果醋") == 1.0f,
              "数字前缀 7464 只扩展到 7464486");
        hits.clear();
        t.Prefix("7426", hits);
        Check(hits.size() == 1 && CountOf(hits, "偏爱") == 2.0f,
              "数字前缀 7426 不混入其他数字键");

        /* 防呆：无任何可编码字符的键必须被拒绝，不能挂到根上 */
        t.Add("!!!", "脏数据", 9.0f);
        t.Add("。。。", "脏数据2", 9.0f);
        hits.clear();
        t.Exact("!!!", hits);
        Check(hits.empty(), "非法键 Exact 返回空");
        hits.clear();
        t.Exact("???", hits);
        Check(hits.empty(), "另一个非法键查不到任何东西");
        hits.clear();
        t.Prefix("", hits);
        bool polluted = false;
        for (const auto& h : hits) {
            if (h.word == "脏数据" || h.word == "脏数据2") polluted = true;
        }
        Check(!polluted && hits.size() == 4, "全库遍历只有 4 条合法词");
        hits.clear();
        t.Exact("pingguo", hits);
        Check(hits.size() == 1 && CountOf(hits, "苹果") == 3.0f,
              "数字键与字母键互不干扰");
        Check(t.Save(), "数字键快照写入成功");
    }
    {
        UserTrie t;
        t.Open(dat, log);
        std::vector<UserHit> hits;
        t.Exact("7464486", hits);
        Check(hits.size() == 1 && CountOf(hits, "苹果醋") == 1.0f,
              "重启后数字键 7464486 仍独立");
        hits.clear();
        t.Exact("7426", hits);
        Check(hits.size() == 1 && CountOf(hits, "偏爱") == 2.0f,
              "重启后数字键 7426 仍独立");
        hits.clear();
        t.Prefix("7464", hits);
        Check(hits.size() == 1 && CountOf(hits, "苹果醋") == 1.0f,
              "重启后数字前缀不串键");
    }
}

/* 构造容易撞车的数据：大量共享前缀，强制触发节点搬迁 */
static void TestRelocation(const char* dat, const char* log) {
    std::printf("[节点搬迁]\n");
    std::remove(dat);
    std::remove(log);

    UserTrie t;
    t.Open(dat, log);

    /* 26 个首字母各挂 26 个第二字母，再各挂 26 个第三字母 */
    int added = 0;
    for (int a = 0; a < 26; ++a) {
        char py[8];
        py[0] = (char)('a' + a);
        py[1] = 0;
        t.Add(py, "单", 1.0f);
        ++added;
        for (int b = 0; b < 26; ++b) {
            py[1] = (char)('a' + b);
            py[2] = 0;
            t.Add(py, "双", 1.0f);
            ++added;
        }
    }

    int bad = 0;
    for (int a = 0; a < 26; ++a) {
        char py[8];
        py[0] = (char)('a' + a);
        py[1] = 0;
        std::vector<UserHit> hits;
        t.Exact(py, hits);
        if (hits.size() != 1 || CountOf(hits, "单") != 1.0f) ++bad;
        for (int b = 0; b < 26; ++b) {
            py[1] = (char)('a' + b);
            py[2] = 0;
            hits.clear();
            t.Exact(py, hits);
            if (hits.size() != 1 || CountOf(hits, "双") != 1.0f) ++bad;
        }
    }
    char buf[96];
    std::snprintf(buf, sizeof(buf), "密集前缀 %d 条全部可查（失败 %d）", added, bad);
    Check(bad == 0, buf);

    Check(t.SlotCount() > t.NodeCount(), "槽位数大于节点数（稀疏但合理）");
    std::printf("        节点 %zu / 槽位 %zu（稀疏度 %.2fx）\n",
                t.NodeCount(), t.SlotCount(),
                (double)t.SlotCount() / (double)(t.NodeCount() + 1));
}

static void TestPersistence(const char* dat, const char* log) {
    std::printf("[快照与 WAL]\n");
    std::remove(dat);
    std::remove(log);

    {
        UserTrie t;
        t.Open(dat, log);
        t.Add("zhongguo", "中国", 2.0f);
        t.Add("zhongguo", "众过", 1.0f);
        t.Add("zhongwen", "中文", 3.0f);
        Check(t.Save(), "快照写入成功");
        Check(t.PendingLog() == 0, "快照后待整理日志归零");
    }

    {
        UserTrie t;
        t.Open(dat, log);
        std::vector<UserHit> hits;
        t.Exact("zhongguo", hits);
        Check(hits.size() == 2 && CountOf(hits, "中国") == 2.0f, "从快照恢复数据");
        hits.clear();
        t.Exact("zhongwen", hits);
        Check(hits.size() == 1 && CountOf(hits, "中文") == 3.0f, "从快照恢复权重");
    }

    /* 只写日志不存快照，模拟崩溃 */
    std::remove(dat);
    std::remove(log);
    {
        UserTrie t;
        t.Open(dat, log);
        t.Add("youwenti", "有问题", 1.0f);
        /* 不 Save 直接析构 */
    }
    {
        UserTrie t;
        t.Open(dat, log);
        std::vector<UserHit> hits;
        t.Exact("youwenti", hits);
        Check(hits.size() == 1 && CountOf(hits, "有问题") == 1.0f,
              "崩溃后靠 WAL 重放恢复");
    }

    /* 快照 + 后续增量日志并存 */
    {
        UserTrie t;
        t.Open(dat, log);
        t.Add("yiranyouwenti", "依然有问题", 1.0f);
        t.Save();
        t.Add("kaifa", "开发", 4.0f);
    }
    {
        UserTrie t;
        t.Open(dat, log);
        std::vector<UserHit> hits;
        t.Exact("youwenti", hits);
        Check(hits.size() == 1, "快照里的旧数据还在");
        hits.clear();
        t.Exact("kaifa", hits);
        Check(hits.size() == 1 && CountOf(hits, "开发") == 4.0f,
              "快照之后新增的日志也重放回来");
    }
}

/* WAL 日期列：重放必须恢复事件日，而不是把 pad 重置为重放日。
   旧版 WAL 只有 3 列（无日期），每次重启重放都会把未压缩条目的
   last_day 刷成"今天"——轻中度用户（写入未达 compact_threshold、
   迟迟不整理快照）的遗忘曲线被永久冻结，压缩前持续失效。 */
static void TestWALDay(const char* dat, const char* log) {
    std::printf("[WAL 日期列与重启衰减]\n");
    const uint16_t today = (uint16_t)(std::time(nullptr) / 86400);

    /* 1) 新格式 4 列 WAL（无快照直接重放）：last_day 必须等于事件日。
          旧代码会把 pad 刷成今天 → 这条断言失败，是真正的回归信号。 */
    {
        std::remove(dat);
        std::remove(log);
        FILE* f = std::fopen(log, "wb");
        std::fprintf(f, "kaifa\t开发\t1\t1000\n");
        std::fclose(f);
        UserTrie t;
        t.Open(dat, log);
        std::vector<UserHit> hits;
        t.Exact("kaifa", hits);
        Check(hits.size() == 1 && CountOf(hits, "开发") == 1.0f &&
              hits[0].last_day == 1000,
              "4 列 WAL 重放恢复事件日（last_day=1000，非今天）");
    }

    /* 2) 活写 → 重启：WAL 必须带日期列，重启后 last_day = 写入日 */
    {
        std::remove(dat);
        std::remove(log);
        {
            UserTrie t;
            t.Open(dat, log);
            t.Add("shezhi", "设置", 1.0f);
            /* 不 Save 直接析构，模拟未达整理阈值 */
        }
        {
            UserTrie t2;
            t2.Open(dat, log);
            std::vector<UserHit> hits;
            t2.Exact("shezhi", hits);
            Check(hits.size() == 1 && hits[0].count == 1.0f &&
                  hits[0].last_day == today,
                  "活写 WAL 带日期列，重启后 last_day=写入日");
        }
        std::ifstream lf(log);
        std::string line;
        std::getline(lf, line);
        Check((int)std::count(line.begin(), line.end(), '\t') == 3,
              "WAL 行是 4 列（拼音/词/次数/日期）");
    }

    /* 3) 旧 3 列行（升级遗留）：count 正常累加，已有条目 pad 不被重置 */
    {
        std::remove(dat);
        std::remove(log);
        {
            UserTrie t;
            t.Open(dat, log);
            t.Add("laojian", "老键", 1.0f);
            t.Save();   /* 快照含 pad，WAL 截断 */
        }
        {
            std::ofstream lf(log, std::ios::app);
            lf << "laojian\t老键\t1\n";   /* 手工追加旧格式行 */
        }
        UserTrie t2;
        t2.Open(dat, log);
        std::vector<UserHit> hits;
        t2.Exact("laojian", hits);
        Check(hits.size() == 1 && CountOf(hits, "老键") == 2.0f &&
              hits[0].last_day == today,
              "旧 3 列行：count 累加、已有条目 pad 不被重置");
    }
}

/* 大规模随机数据：正确性 + 性能 + 内存 */
static void TestScale(const char* dat, const char* log) {
    std::printf("[规模与性能]\n");
    std::remove(dat);
    std::remove(log);

    static const char* kSyl[] = {
        "zhong", "guo", "ren", "min", "kai", "fa", "shi", "jie", "xian",
        "dai", "hua", "wen", "zi", "shu", "ru", "yu", "yan", "jiu", "xue",
        "sheng", "huo", "gong", "zuo", "dian", "nao", "shou", "ji", "wang",
        "luo", "cheng", "xu", "she", "ji", "jing", "ji", "guan", "li"
    };
    static const char* kHan[] = {
        "中", "国", "人", "民", "开", "发", "时", "界", "现", "代", "化",
        "文", "字", "输", "入", "语", "言", "研", "究", "学", "生", "活",
        "工", "作", "电", "脑", "手", "机", "网", "络", "程", "序", "设",
        "计", "经", "济", "管", "理", "系", "统", "数", "据"
    };
    const int nSyl = (int)(sizeof(kSyl) / sizeof(kSyl[0]));
    const int nHan = (int)(sizeof(kHan) / sizeof(kHan[0]));

    struct Item { std::string py, word; };
    std::vector<Item> items;

    std::mt19937 rng(20261129);
    for (int i = 0; i < 5000; ++i) {
        int parts = 1 + (int)(rng() % 4);
        std::string py;
        for (int k = 0; k < parts; ++k) py += kSyl[rng() % nSyl];
        int chars = (int)(rng() % 4) + 1;
        std::string word;
        for (int k = 0; k < chars; ++k) word += kHan[rng() % nHan];
        items.push_back({py, word});
    }

    UserTrie t;
    t.Open(dat, log);

    auto t0 = std::chrono::steady_clock::now();
    for (const auto& it : items) t.Add(it.py, it.word, 1.0f);
    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    int missing = 0;
    std::string first_missing, first_key;
    for (const auto& it : items) {
        std::vector<UserHit> hits;
        t.Exact(it.py, hits);
        if (CountOf(hits, it.word) < 1.0f) {
            ++missing;
            if (first_missing.empty()) {
                first_missing = it.word;
                first_key = it.py;
            }
        }
    }

    char buf[160];
    std::snprintf(buf, sizeof(buf), "随机 %zu 条全部可查（缺失 %d）", items.size(), missing);
    Check(missing == 0, buf);
    if (missing) {
        std::printf("        首个缺失：py='%s' word='%s' len=%zu\n",
                    first_key.c_str(), first_missing.c_str(), first_key.size());
    }

    std::printf("        插入 %.1f ms，节点 %zu，槽位 %zu（%.2fx），内存 %.2f MB\n",
                ms, t.NodeCount(), t.SlotCount(),
                (double)t.SlotCount() / (double)(t.NodeCount() + 1),
                (double)t.MemoryBytes() / (1024.0 * 1024.0));

    auto t2 = std::chrono::steady_clock::now();
    int visited = 0;
    for (int i = 0; i < 1000; ++i) {
        std::vector<UserHit> hits;
        t.Prefix("kai", hits);
        visited += (int)hits.size();
    }
    auto t3 = std::chrono::steady_clock::now();
    double pms = std::chrono::duration<double, std::milli>(t3 - t2).count();
    std::printf("        前缀查询 1000 次 %.1f ms（累计命中 %d）\n", pms, visited);
    Check(pms < 2000.0, "前缀查询性能可接受");

    auto t4 = std::chrono::steady_clock::now();
    Check(t.Save(), "大规模快照写入成功");
    auto t5 = std::chrono::steady_clock::now();
    std::printf("        快照 %.1f ms，文件 %.2f MB\n",
                std::chrono::duration<double, std::milli>(t5 - t4).count(),
                (double)t.MemoryBytes() / (1024.0 * 1024.0));

    UserTrie r;
    r.Open(dat, log);
    Check(r.EntryCount() == t.EntryCount(), "重新加载后条目数一致");
    int lost = 0;
    for (const auto& it : items) {
        std::vector<UserHit> hits;
        r.Exact(it.py, hits);
        if (CountOf(hits, it.word) < 1.0f) ++lost;
    }
    Check(lost == 0, "重新加载后全部仍可查");
}

int main() {
    const char* dat = "build/test_user_trie.dat";
    const char* log = "build/test_user_trie.log";

    std::printf("==== 用户词库 DAT 单元测试 ====\n");
    TestBasics(dat, log);
    TestPrefix(dat, log);
    TestDigitKeysAndGuard(dat, log);
    TestRelocation(dat, log);
    TestPersistence(dat, log);
    TestWALDay(dat, log);
    TestScale(dat, log);

    std::remove(dat);
    std::remove(log);
    std::printf("==== %s（失败 %d 项）====\n", g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}

/* build_eng.cpp — 构建英文候选词库 eng.bin
 *
 * 输入：
 *   data/subtlex-index.json   SUBTLEX-US 口语词频表（74,286 词，按词频降序）。
 *                             来源：npm 包 subtlex-word-frequencies（ISC），
 *                             数据出自 Brysbaer & Davis (2011) SUBTLEX-US
 *                             （美国电影字幕语料，https://www.ugent.be/pp/
 *                             expph/wp-content/uploads/subtlexus.html，
 *                             供研究使用请注明出处）。词频计数本身是事实数据。
 *   tools/eng_curated.txt     人工整理的科技/品牌/缩写补充词表（含估计词频）。
 *
 * 规则：
 *   - 只收 ^[a-z]{2,}$ 的纯小写词（字幕语料里的 I/s/t/don't 等一律丢掉：
 *     单字母词永远轮不到候选——统一查询的单字母路径只出汉字；带撇号/大写/
 *     数字的词与拼音输入习惯冲突）。
 *   - SUBTLEX 按词频取前 TOP_N 条；curated 只补 SUBTLEX 没有的词（去重，
 *     已存在的以 SUBTLEX 词频为准）。
 *   - 词频统一换算成「每百万词频」，core 侧用 10000+log10(freq)*100 折权重。
 *
 * 输出 data/eng.bin（小端）：
 *   magic   "DPENG001"         8 字节
 *   count   u32                词条数
 *   词条×count：u16 len | len 字节单词(小写) | u32 每百万词频
 *   词条按单词升序排列，core 侧二分找前缀区间。
 *
 * 用法（仓库根目录）：
 *   g++ -std=c++17 -O2 -o build/build_eng tools/build_eng.cpp
 *   ./build/build_eng [subtlex.json] [curated.txt] [eng.bin]
 */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <algorithm>

static const int TOP_N = 30000;   /* SUBTLEX 取前多少词 */

static bool IsGoodWord(const std::string& s) {
    if (s.size() < 2 || s.size() > 32) return false;
    for (char c : s) {
        if (c < 'a' || c > 'z') return false;
    }
    return true;
}

static void PutU16(std::vector<unsigned char>& out, uint16_t v) {
    out.push_back((unsigned char)(v & 0xFF));
    out.push_back((unsigned char)((v >> 8) & 0xFF));
}

static void PutU32(std::vector<unsigned char>& out, uint32_t v) {
    out.push_back((unsigned char)(v & 0xFF));
    out.push_back((unsigned char)((v >> 8) & 0xFF));
    out.push_back((unsigned char)((v >> 16) & 0xFF));
    out.push_back((unsigned char)((v >> 24) & 0xFF));
}

/* ---------- 极简 JSON 扫描：{"word":"...","count":N}, ... ---------- */

struct Entry {
    std::string word;
    long long count;
};

static bool ParseSubtlexJson(const std::string& path, std::vector<Entry>* out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path.c_str());
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string buf((size_t)size, '\0');
    if (fread(&buf[0], 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        fprintf(stderr, "short read %s\n", path.c_str());
        return false;
    }
    fclose(f);

    size_t pos = 0;
    const std::string KW = "\"word\"";
    const std::string KC = "\"count\"";
    while (true) {
        size_t p = buf.find(KW, pos);
        if (p == std::string::npos) break;
        /* 跳过 ":  和开引号 */
        size_t q = buf.find('"', p + KW.size());
        if (q == std::string::npos) break;
        size_t r = buf.find('"', q + 1);
        if (r == std::string::npos) break;
        Entry e;
        e.word = buf.substr(q + 1, r - q - 1);
        /* 找紧随的 "count" */
        size_t c = buf.find(KC, r);
        if (c == std::string::npos) break;
        size_t colon = buf.find(':', c + KC.size());
        if (colon == std::string::npos) break;
        e.count = strtoll(buf.c_str() + colon + 1, nullptr, 10);
        out->push_back(std::move(e));
        pos = colon + 1;
    }
    return !out->empty();
}

static bool ParseCurated(const std::string& path,
                         std::vector<std::pair<std::string, long long>>* out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path.c_str());
        return false;
    }
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char* hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char word[64] = {0};
        long long freq = 0;
        if (sscanf(line, "%63s %lld", word, &freq) != 2) continue;
        std::string w(word);
        if (!IsGoodWord(w)) continue;
        if (freq < 1) freq = 1;
        out->emplace_back(w, freq);
    }
    fclose(f);
    return true;
}

int main(int argc, char** argv) {
    std::string json_path = argc > 1 ? argv[1] : "data/subtlex-index.json";
    std::string curated_path = argc > 2 ? argv[2] : "tools/eng_curated.txt";
    std::string out_path = argc > 3 ? argv[3] : "data/eng.bin";

    std::vector<Entry> all;
    if (!ParseSubtlexJson(json_path, &all)) return 1;
    printf("subtlex entries parsed: %zu\n", all.size());

    /* 过滤 + 总词频（换算每百万用） */
    std::vector<Entry> filtered;
    long long total = 0;
    for (const Entry& e : all) {
        if (!IsGoodWord(e.word)) continue;
        if (e.count < 1) continue;
        filtered.push_back(e);
        total += e.count;
    }
    printf("after a-z filter: %zu (total tokens %lld)\n", filtered.size(), total);
    if (filtered.empty() || total <= 0) return 1;

    /* 按词频降序取前 TOP_N */
    std::sort(filtered.begin(), filtered.end(),
              [](const Entry& a, const Entry& b) { return a.count > b.count; });
    if ((int)filtered.size() > TOP_N) filtered.resize(TOP_N);

    std::unordered_map<std::string, long long> freq;
    for (const Entry& e : filtered) {
        /* 已按词频降序，同词重复只留首条（最大） */
        if (freq.find(e.word) == freq.end()) freq[e.word] = e.count;
    }

    /* curated 补词（去重） */
    std::vector<std::pair<std::string, long long>> curated;
    if (!ParseCurated(curated_path, &curated)) return 1;
    int added = 0;
    for (const auto& kv : curated) {
        if (freq.find(kv.first) == freq.end()) {
            freq[kv.first] = kv.second;
            ++added;
        }
    }
    printf("curated entries: %zu (added %zu new)\n", curated.size(), (size_t)added);

    /* 按单词升序 */
    std::vector<std::pair<std::string, long long>> words(freq.begin(), freq.end());
    std::sort(words.begin(), words.end(),
              [](const std::pair<std::string, long long>& a,
                 const std::pair<std::string, long long>& b) {
                  return a.first < b.first;
              });

    /* 写 eng.bin */
    std::vector<unsigned char> out;
    out.reserve(words.size() * 12 + 64);
    const char kMagic[8] = {'D','P','E','N','G','0','0','1'};   /* "DPENG001" */
    out.insert(out.end(), kMagic, kMagic + 8);
    PutU32(out, (uint32_t)words.size());
    for (const auto& kv : words) {
        uint32_t per_million =
            (uint32_t)llround((double)kv.second * 1e6 / (double)total);
        if (per_million < 1) per_million = 1;
        PutU16(out, (uint16_t)kv.first.size());
        out.insert(out.end(), kv.first.begin(), kv.first.end());
        PutU32(out, per_million);
    }

    FILE* fo = fopen(out_path.c_str(), "wb");
    if (!fo) {
        fprintf(stderr, "cannot write %s\n", out_path.c_str());
        return 1;
    }
    fwrite(&out[0], 1, out.size(), fo);
    fclose(fo);
    printf("wrote %s: %zu words, %zu bytes\n", out_path.c_str(), words.size(),
           out.size());
    return 0;
}
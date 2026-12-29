#include "ime_core.h"
#include "ime_emoji.h"
#include "ime_filemap.h"
#include "ime_fst.h"
#include "ime_syllables.h"
#include "ime_t9.h"
#include "ime_user_trie.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <new>
#include <sstream>
#include <string_view>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ime_internal.h"
#include "ime_rerank.h"
#include "ime_build.h"
#include "ime_config.h"

std::string g_last_error;

void set_error(const char* msg) { g_last_error = msg ? msg : ""; }

namespace {
/* user.txt → 同目录同名的 user.dat 快照，原 txt 直接当 WAL 用，零迁移 */
std::string DatPathOf(const std::string& user_path) {
    size_t dot = user_path.find_last_of('.');
    size_t sep = user_path.find_last_of("\\/");
    if (dot != std::string::npos && (sep == std::string::npos || dot > sep)) {
        return user_path.substr(0, dot) + ".dat";
    }
    return user_path + ".dat";
}

/* 简拼索引与候选表同目录，固定叫 abbrev.bin —— 不需要改打开参数 */
std::string AbbrevPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "abbrev.bin";
    return p.substr(0, sep + 1) + "abbrev.bin";
}

/* 首字母单字表与候选表同目录，固定叫 initial.bin —— 声母整句降级用 */
std::string InitialPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "initial.bin";
    return p.substr(0, sep + 1) + "initial.bin";
}

/* 表情索引与候选表同目录，缺文件时表情功能自动关闭 */
std::string EmojiPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "emoji.bin";
    return p.substr(0, sep + 1) + "emoji.bin";
}

/* 英文词库与候选表同目录，固定叫 eng.bin —— 可选文件：缺失时英文候选
   自动关闭；下载放入后由 ensure_fresh 在查询时发现，无需重启 */
std::string EngPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "eng.bin";
    return p.substr(0, sep + 1) + "eng.bin";
}

/* 取路径的目录部分（含结尾分隔符）；没有分隔符返回空 */
std::string DirOf(const std::string& p) {
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return {};
    return p.substr(0, sep + 1);
}

/* 目录 + 文件名（目录为空时只返回文件名） */
std::string JoinPath(const std::string& dir, const std::string& name) {
    if (dir.empty()) return name;
    char last = dir[dir.size() - 1];
    if (last == '/' || last == '\\') return dir + name;
    return dir + "/" + name;
}

/* 字级搭配种子与候选表同目录：优先 bigram_seed.bin，缺失时退回 .txt */
#if DAPENGIME_HAVE_NGRAM
std::string SeedBigramBinPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "bigram_seed.bin";
    return p.substr(0, sep + 1) + "bigram_seed.bin";
}

std::string SeedBigramPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "bigram_seed.txt";
    return p.substr(0, sep + 1) + "bigram_seed.txt";
}

/* 词级搭配表与候选表同目录，固定叫 word_bigram.bin */
std::string WordBigramPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "word_bigram.bin";
    return p.substr(0, sep + 1) + "word_bigram.bin";
}

/* 三元搭配表同样同目录，固定叫 word_trigram.bin */
std::string WordTrigramPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "word_trigram.bin";
    return p.substr(0, sep + 1) + "word_trigram.bin";
}

/* 词频 unigram 同样同目录，固定叫 word_unigram.bin（缺失时退回词典权重） */
std::string WordUnigramPathOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "word_unigram.bin";
    return p.substr(0, sep + 1) + "word_unigram.bin";
}
#endif  // DAPENGIME_HAVE_NGRAM

/* 端侧神经重排器模型目录：候选表同级的 reranker/ 子目录，放 lm_step.ort /
   model.json / vocab.json。目录或文件缺失时重排自动关闭（句柄为 nullptr）。 */
#if DAPENGIME_HAVE_RERANK
std::string RerankerDirOf(const char* cand_path) {
    std::string p(cand_path ? cand_path : "");
    size_t sep = p.find_last_of("\\/");
    if (sep == std::string::npos) return "reranker";
    return p.substr(0, sep + 1) + "reranker";
}
#endif  // DAPENGIME_HAVE_RERANK

/* 用户 bigram 与 user.txt 同目录，固定叫 bigram.txt */
std::string BigramPathOf(const std::string& user_path) {
    size_t sep = user_path.find_last_of("\\/");
    if (sep == std::string::npos) return "bigram.txt";
    return user_path.substr(0, sep + 1) + "bigram.txt";
}

/* 读 bigram.txt：每行 "前词\t后词\t次数"。坏行跳过，文件不存在当冷启动。 */
void LoadBigram(const std::string& path,
                std::unordered_map<std::string, float>& out) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return;
    std::string line;
    int guard = 0;
    while (std::getline(in, line) && ++guard < 2000000) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        std::string a = line.substr(0, t1);
        std::string b = line.substr(t1 + 1, t2 - t1 - 1);
        if (a.empty() || b.empty()) continue;
        float c = (float)std::atof(line.c_str() + t2 + 1);
        if (c <= 0.0f) continue;
        out[a + '\x01' + b] = c;
    }
}
}  // namespace

extern "C" {

IME_API ImeEngine* ime_open(const char* fst_path, const char* keys_path,
                            const char* cand_path, const char* user_path) {
    g_last_error.clear();
    ImeEngine* eng = new (std::nothrow) ImeEngine();
    if (!eng) { set_error("内存不足"); return nullptr; }

    if (!eng->fst.open(fst_path, keys_path)) {
        set_error("无法打开 FST 或 key 索引");
        delete eng;
        return nullptr;
    }
    if (!eng->cand.open(cand_path)) {
        delete eng;
        return nullptr;
    }
    if (user_path) {
        eng->user_path = user_path;
        eng->has_user_path = true;
        eng->user_dat = DatPathOf(eng->user_path);
        eng->user.Open(eng->user_dat, eng->user_path);
        eng->bigram_path = BigramPathOf(eng->user_path);
        eng->has_bigram_path = true;
        LoadBigram(eng->bigram_path, eng->bigram);
    }
    /* 以下四张 ngram 表只在常规构建加载（均为可选文件，缺失即降级）。
       DAPENGIME_LITE 不加载也不随包分发：整句解码退回词典 unigram 权重，
       重排退化成纯候选顺序，全拼 / 简拼 / 组句逻辑本身不受影响。 */
#if DAPENGIME_HAVE_NGRAM
    /* 字级搭配种子：优先 mmap 预编译索引，缺失时退回文本解析。
       都没有就当没有，组句退化成纯 unigram */
    if (!eng->seed_bin.open(SeedBigramBinPathOf(cand_path).c_str())) {
        LoadBigram(SeedBigramPathOf(cand_path), eng->seed_bi);
    }
    /* 词级搭配表：构建期从开源语料统计，老安装包里没有就静默降级 */
    eng->word_bin.open(WordBigramPathOf(cand_path).c_str(), kWordBiMagic, true);
    /* 三元搭配表：只给整句 n-best 重排用，缺失时重排退化成只用 bigram */
    eng->word_tri.open(WordTrigramPathOf(cand_path).c_str(), kWordTriMagic);
    /* 词频 unigram：整句解码优先用新语料词频，缺失时退回词典权重 */
    eng->word_uni.open(WordUnigramPathOf(cand_path).c_str(), kWordUniMagic);
#endif  // DAPENGIME_HAVE_NGRAM
    /* 简拼索引是可选的：老安装包里没有 abbrev.bin 就静默降级 */
    eng->abbrev.open(AbbrevPathOf(cand_path).c_str());
    eng->abbrev.attach(&eng->fst, &eng->cand);
    /* 首字母单字表同样可选：没有 initial.bin 时声母整句只走多字词 */
    eng->initial.open(InitialPathOf(cand_path).c_str());
    /* 表情索引同样可选，缺失不影响文字输入 */
    eng->emoji.load(EmojiPathOf(cand_path));
    /* 数据目录候选（按需下载的词库放这里）：系统词典目录（candidates.bin
       同目录）、用户数据目录（user_path 所在目录）、配置目录
       （ime_config_data_dir，XDG_DATA_HOME 被设置时与用户目录不同）。
       英文词库/专业词库都在这几个目录里找，设置页下载即生效。 */
    std::vector<std::string> data_dirs;
    auto add_data_dir = [&data_dirs](const std::string& d) {
        if (d.empty()) return;
        for (const std::string& e : data_dirs) {
            if (e == d) return;
        }
        data_dirs.push_back(d);
    };
    add_data_dir(DirOf(cand_path ? cand_path : ""));
    if (user_path) add_data_dir(DirOf(user_path));
    {
        char cdir[512];
        if (ime_config_data_dir(cdir, (int)sizeof cdir) > 0) {
            add_data_dir(cdir);
        }
    }
    /* 英文词库同样可选：缺失时英文候选自动关闭。多候选路径按
       配置/用户目录优先（设置页按需下载的版本），系统词典目录兜底；
       ensure_fresh 会在每次查询时发现新下载好的 eng.bin */
    {
        std::vector<std::string> eng_paths;
        for (auto it = data_dirs.rbegin(); it != data_dirs.rend(); ++it) {
            const std::string p = JoinPath(*it, "eng.bin");
            bool dup = false;
            for (const std::string& e : eng_paths) {
                if (e == p) { dup = true; break; }
            }
            if (!dup) eng_paths.push_back(p);
        }
        if (eng_paths.empty()) eng_paths.push_back(EngPathOf(cand_path));
        eng->english.set_paths(eng_paths);
        eng->english.load();
    }
    /* 专业领域词库（按需下载）：扫描各数据目录的 pro/ 子目录，
       一个文件都没有时自动关闭；ensure_fresh 查询时核对，下载即时生效。
       启用清单（设置页勾选框写的 enabled.txt）在 LoadEnabledList 里
       按目录反序扫描，找到的第一份为准。 */
    eng->pro.set_dirs(data_dirs);
    eng->pro.load_all();
#if DAPENGIME_HAVE_RERANK
    /* 端侧神经重排器：常规构建全平台编入（ort 硬依赖，各平台构建脚本保证）。
       模型目录/文件缺失或加载失败时句柄为 nullptr，整句重排自动跳过，
       不影响任何现有行为。DAPENGIME_RERANK=0 可显式关闭（测试对比用）。
       DAPENGIME_LITE 下 NeuralRerankOpen 是恒返 nullptr 的桩，reranker
       保持空，整句直接按 n-best 顺序上屏。 */
    {
        const char* rr_env = std::getenv("DAPENGIME_RERANK");
        if (!rr_env || rr_env[0] != '0') {
            eng->reranker = NeuralRerankOpen(RerankerDirOf(cand_path).c_str());
        }
    }
#endif  // DAPENGIME_HAVE_RERANK
    return eng;
}

IME_API void ime_user_wipe(ImeEngine* eng) {
    if (!eng) return;
    std::lock_guard<std::mutex> lock(eng->api_mutex);
    /* 删旧文件（用户词 WAL/快照、用户 bigram），再把内存词库重开成空。
       设置页「清空用户词库」走平台外壳的标记文件协议调到这儿：
       光删文件不行——引擎进程里的 UserTrie 还持有旧数据，学习时会
       把旧内容原样写回磁盘。 */
    if (eng->has_user_path) {
        std::remove(eng->user_path.c_str());
        std::remove(eng->user_dat.c_str());
        eng->user.Open(eng->user_dat, eng->user_path);
    }
    if (eng->has_bigram_path) {
        std::remove(eng->bigram_path.c_str());
        eng->bigram.clear();
    }
    eng->user_initials_valid = false;   /* 声母索引下次查询重建 */
}

IME_API int ime_query_sentence(ImeEngine* eng, const char* pinyin,
                               int max_results, ImeCandidate* out) {
    if (!eng || !pinyin || !out || max_results <= 0) return 0;
    /* 原样传给 DecodeSentence：' 是音节分隔符，必须保留；
       只把非小写字母的字符剔掉（大写由调用方先转小写） */
    std::string raw;
    int letters = 0;
    for (const char* p = pinyin; *p; ++p) {
        if (*p >= 'a' && *p <= 'z') { raw.push_back(*p); ++letters; }
        else if (*p == '\'') raw.push_back(*p);
    }

    std::vector<DecodedSentence> cands;
    /* 多要几条：下面会过滤掉 3 字以下的短句，不预留余地会把好候选顶掉 */
    if (!DecodeSentence(eng, raw, max_results + 4, &cands)) return 0;
    return FormatSentenceCandidates(cands, letters, max_results, out);
}

IME_API int ime_query_abbrev_sentence(ImeEngine* eng, const char* initials,
                                      int max_results, ImeCandidate* out) {
    if (!eng || !initials || !out || max_results <= 0) return 0;
    const std::string key(initials);
    /* 整串本身就是合法拼音（dao / nihao）时，说明用户在打全拼：
       交给全拼路径，不能拆成 da|o 冒出"蛋糕偶"这类声母整句候选。
       混拼（ime_query_mix）也有同一条守卫。 */
    if (CanSplitAll(key)) return 0;
    std::vector<DecodedInitials> cands;
    if (!DecodeInitials(eng, key, max_results, &cands)) return 0;

    /* 首词相同、分数相差不大的多词候选，按尾词的词内搭配紧密度打破平手。
       mihss 的 模糊搜索 / 模糊损失 都来自 mi≈mo + ss，单看词频 损失 更高，
       但 搜索 本身是更紧的词，用户打的正是 模糊搜索。只重排近分同首词、
       且词数相同的一组，明显更优的候选不受影响。

       词数必须相同：mianqiangnengyongl 里 勉强|能|用来(3 词，全拼覆盖更完整)
       与 勉强|女儿|能够|用来(4 词) 分数接近，但后者尾词「用来」是双字、
       前者尾词「来」是单字，拿 WordTightness 跨词数比较会把声母凑句顶到
       全拼句前面——语料里 能够|用来 这种搭配一进表就会复现。 */
    const float kTieMargin = 0.6f;
    for (size_t i = 0; i + 1 < cands.size();) {
        size_t j = i + 1;
        while (j < cands.size() &&
               cands[j].words.size() >= 2 &&
               cands[j].words.size() == cands[i].words.size() &&
               cands[j].words.front() == cands[i].words.front() &&
               cands[i].score - cands[j].score <= kTieMargin) {
            ++j;
        }
        if (j - i > 1 && cands[i].words.size() >= 2) {
            std::stable_sort(cands.begin() + i, cands.begin() + j,
                [eng](const DecodedInitials& a, const DecodedInitials& b) {
                    return WordTightness(eng, a.words.back()) >
                           WordTightness(eng, b.words.back());
                });
        }
        i = j;
    }

    int n = 0;
    for (const auto& c : cands) {
        std::string joined;
        for (const auto& w : c.words) joined += w;
        if (joined.size() >= sizeof(out[0].word)) continue;
        std::strncpy(out[n].word, joined.c_str(), sizeof(out[n].word) - 1);
        out[n].word[sizeof(out[n].word) - 1] = '\0';
        out[n].weight = c.score;
        out[n].is_user = 0;
        out[n].pinyin_len = (int)key.size();   /* 选中即吃掉整串 */
        if (++n >= max_results) break;
    }
    return n;
}

/* 列出一段字母串所有"缩写形态"：每个音节要么保留全拼、要么只留声母。
   dabaosc → dbsc（da|bao|s|c）。学词时用它把同一个词也挂到缩写键上：
   用户用全拼/混打选过一次「打包上传」，下次打 dbsc 就能直接出。 */
static void EnumerateAbbrevKeys(const std::string& s, size_t pos,
                                std::string* key,
                                std::unordered_set<std::string>* out,
                                int* budget) {
    if (*budget <= 0) return;
    if (pos == s.size()) {
        if (key->size() >= 2 && out->insert(*key).second) --*budget;
        return;
    }
    const char c = s[pos];
    const bool init = std::strchr("bpmfdtnlgkhjqxrzcsyw", c) != nullptr;
    /* 双字母声母 zh/ch/sh 也要能整体当一个键位 */
    bool two = false;
    if (pos + 1 < s.size()) {
        const char c1 = s[pos + 1];
        two = (c == 'z' && c1 == 'h') || (c == 'c' && c1 == 'h') ||
              (c == 's' && c1 == 'h');
    }
    if (two) {
        key->push_back(c);
        EnumerateAbbrevKeys(s, pos + 2, key, out, budget);
        key->pop_back();
    }
    if (init) {
        key->push_back(c);
        EnumerateAbbrevKeys(s, pos + 1, key, out, budget);
        key->pop_back();
    }
    for (int len = 2; len <= 6 && pos + (size_t)len <= s.size(); ++len) {
        if (!SyllableIndex::IsSyllable(s, (int)pos, len)) continue;
        key->push_back(c);
        EnumerateAbbrevKeys(s, pos + (size_t)len, key, out, budget);
        key->pop_back();
    }
}

/* 「只上屏不学词」判据在 ime_internal.h 的 IsPureLowerEnglish（查询
   源头打负号、学词入口闸门、session 选词层共用）。用户词库和 bigram
   服务的是中文输入，把英文条目学进去，之后打它的拼音会顶着用户权重
   压掉真候选（bj→兵 同一个坑）。直调 ime_learn 的宿主不经过
   session 层，闸门落在学词入口本身：纯小写 a-z 拒收；android/java、
   C++ 这类带符号的 ASCII 词条不拦。 */

IME_API void ime_learn_abbrev_sentence(ImeEngine* eng, const char* initials,
                                       const char* sentence, float delta) {
    if (!eng || !initials || !sentence || delta <= 0) return;
    const std::string key(initials);
    const std::string target(sentence);
    if (target.empty()) return;
    if (IsPureLowerEnglish(target)) return;   /* 英文只上屏不学词 */
    eng->user_initials_valid = false;   /* 用户词变了，声母索引下次重建 */

    std::vector<DecodedInitials> cands;
    /* 学词时要拿到"按词拆开"的路径来记 bigram，所以关闭整词置顶 */
    if (DecodeInitials(eng, key, 8, &cands, false)) {
        for (const auto& c : cands) {
            std::string joined;
            for (const auto& w : c.words) joined += w;
            if (joined != target) continue;

            /* 字和词分开处理：
               词组：只记一条"规范声母串"（每音节一个字母，长度=字数），
                     查询时任何组合都会折回这条键，不用把各种形态都存下来。
               单字：没有「缩写」可言（一个音节就是它自己），只在用户敲了
                     完整拼音（key 长度 >= 2）时记一条，1 字母键不进词库，
                     免得被当成词组简拼（li → 里 污染 lixg 的老坑）。 */
            const int chars = Utf8CharCount(target);
            if (chars >= 2 && chars <= 12) {
                /* 完整全拼（nihao 能整段切成音节）时，词频要同时落到全拼键下。
                   否则这里只记声母键 nh，下次打全拼 nihao 走全拼查询，
                   查不到用户词，用户词频对全拼输入就整个失效了——表现就是
                   「全拼选过的词下次还要重新选」。 */
                if (CanSplitAll(key) && WordFitsPinyinLearn(key, target)) {
                    eng->user.Add(key, target, delta);
                    std::vector<ime::UserHit> fsib;
                    eng->user.Exact(key, fsib);
                    for (const auto& h : fsib) {
                        if (h.word != target && h.count > 0.0f) {
                            eng->user.Add(key, h.word, -h.count);
                        }
                    }
                }
                std::string learn_key = key;
                if (key.size() > (size_t)chars) {
                    std::unordered_set<std::string> alt;
                    int budget = 32;
                    std::string buf;
                    EnumerateAbbrevKeys(key, 0, &buf, &alt, &budget);
                    for (const auto& k2 : alt) {
                        if ((int)k2.size() == chars) {
                            learn_key = k2;
                            break;
                        }
                    }
                }
                if (WordFitsPinyinLearn(learn_key, target)) {
                    eng->user.Add(learn_key, target, delta);
                    /* 同一个键下用户这次明确选了别的词：把旧的默认词计数清零
                       （保留可改选回来，但排序掉到"一次选择"之下）。否则旧词
                       靠历史空格上屏/误选被钉在最高档，新选的词永远排不上来
                       —— dbsc 带病上场 vs 打包上传 就是这个问题。 */
                    std::vector<ime::UserHit> sib;
                    eng->user.Exact(learn_key, sib);
                    for (const auto& h : sib) {
                        if (h.word != target && h.count > 0.0f) {
                            eng->user.Add(learn_key, h.word, -h.count);
                        }
                    }
                }
            } else if (chars == 1 && key.size() >= 2 &&
                       WordFitsPinyinLearn(key, target)) {
                eng->user.Add(key, target, delta);
            }

            /* 最近用词：按顺序压栈，最后一个词留在队首（最新） */
            for (const auto& w : c.words) {
                eng->recent_words.push_front(w);
            }
            while (eng->recent_words.size() > 20) eng->recent_words.pop_back();

            /* 逐词记 bigram，与全拼整句上屏走同一套落盘逻辑 */
            std::FILE* fp = nullptr;
            if (eng->has_bigram_path) {
                for (const auto& cur : c.words) {
                    if (!eng->last_word.empty() && eng->last_word != cur &&
                        cur.size() < 32 && eng->last_word.size() < 32) {
                        const std::string bk = eng->last_word + '\x01' + cur;
                        float& cnt = eng->bigram[bk];
                        cnt += delta;
                        if (!fp) fp = std::fopen(eng->bigram_path.c_str(), "ab");
                        if (fp) {
                            std::fprintf(fp, "%s\t%s\t%.0f\n",
                                         eng->last_word.c_str(), cur.c_str(),
                                         (double)cnt);
                        }
                    }
                    eng->last_word = cur;
                }
            } else if (!c.words.empty()) {
                eng->last_word = c.words.back();
            }
            if (fp) std::fclose(fp);
            return;
        }
    }

    /* 解不出这条路径（候选被改过/输入已变）：退回普通学词 */
    ime_learn(eng, initials, sentence, delta);
}

IME_API int ime_split_syllables(const char* pinyin,
                                char out[][32], int max_syllables) {
    if (!pinyin || !out || max_syllables <= 0) return 0;
    /* SplitUnits 已经把 ' 当硬边界处理，这里只需要去掉非法字符的兜底 */
    std::vector<std::string> parts;
    if (!SplitUnits(std::string(pinyin), parts) || parts.empty()) return 0;

    int n = (int)parts.size();
    if (n > max_syllables) n = max_syllables;
    for (int i = 0; i < n; ++i) {
        std::strncpy(out[i], parts[i].c_str(), 31);
        out[i][31] = '\0';
    }
    return n;
}

IME_API void ime_learn(ImeEngine* eng, const char* pinyin,
                       const char* word, float delta) {
    if (!eng || !pinyin || !word || delta <= 0) return;
    std::string py(pinyin), w(word);
    /* 英文只上屏不学词：不进用户词库、不记 bigram/recent_words，
       与 ImeSession 选词层对纯英文候选的拦截完全一致 */
    if (IsPureLowerEnglish(w)) return;
    eng->user_initials_valid = false;   /* 用户词变了，声母索引下次重建 */

    /* 最近上屏：同层候选里给刚用过的词一点加分（最多记 20 个） */
    eng->recent_words.push_front(w);
    if (eng->recent_words.size() > 20) eng->recent_words.pop_back();

    /* ' 只是音节分隔符，不进用户词库的键（查询时会剥掉，存进去就永远查不到） */
    std::string py_key;
    py_key.reserve(py.size());
    for (char c : py) if (c != '\'') py_key.push_back(c);

    /* 整句上屏（>4 字）不塞进用户词库——那种条目下次多半用不上，只会
       把 user.txt 撑大；句子的价值在词与词的搭配上，走下面的 bigram。
       同时校验拼音键装得下这个词：自动成词在边界情况下会拼出
       "neng → 能能用" 这种对不上的条目，学进去就会排在「能」旁边。 */
    const int wc = Utf8CharCount(w);
    if (wc <= 4 && WordFitsPinyinLearn(py, w)) {
        eng->user.Add(py_key, w, delta);
        /* 多字词改选要能翻盘：同键旧词若被选过两次以上（100000+），
           新词只有一次（10200+），不降级就永远排在后面——用户反馈的
           dongsitong 先学「董思同」两次、再选「董思佟」一次就是这种情况。
           与 ime_learn_abbrev_sentence 的缩写键降级保持一致。
           单字不降级：同一个音本来就允许多个常用字各留各的次数。 */
        if (wc >= 2 && delta > 0.0f) {
            std::vector<ime::UserHit> sib;
            eng->user.Exact(py_key, sib);
            for (const auto& h : sib) {
                if (h.word != w && h.count > 0.0f) {
                    eng->user.Add(py_key, h.word, -h.count);
                }
            }
        }
    }

    /* 学 bigram：上一个上屏词 + 这个词。组句靠它消歧
       （"在/再"、"是/事/时"这类纯靠上下文才能定的同音词）。
       整句上屏时用组句的同一套切分拆成词序列，逐对记；
       否则学到的只有整句一个单位，上下文永远学不出来。 */
    std::vector<std::string> seq;
    if (Utf8CharCount(w) > 4) {
        std::string clean;
        for (char c : py) {
            if (c >= 'a' && c <= 'z') clean.push_back(c);
        }
        std::vector<DecodedSentence> cands;
        if (DecodeSentence(eng, clean, 1, &cands) && !cands.empty()) {
            std::string joined;
            for (const auto& x : cands[0].words) joined += x;
            if (joined == w) seq = cands[0].words;   /* 只认能对上原文的切分 */
        }
    }
    if (seq.empty()) seq.push_back(w);

    if (!eng->has_bigram_path) {
        eng->last_word = seq.back();
        return;
    }
    std::FILE* fp = nullptr;
    for (const auto& cur : seq) {
        if (!eng->last_word.empty() && eng->last_word != cur &&
            cur.size() < 32 && eng->last_word.size() < 32) {
            const std::string key = eng->last_word + '\x01' + cur;
            float& c = eng->bigram[key];
            c += delta;
            if (!fp) fp = std::fopen(eng->bigram_path.c_str(), "ab");
            if (fp) {
                std::fprintf(fp, "%s\t%s\t%.0f\n", eng->last_word.c_str(),
                             cur.c_str(), (double)c);
            }
        }
        eng->last_word = cur;
    }
    if (fp) std::fclose(fp);   /* 立即落盘：输入法进程随时可能被结束 */
}

IME_API int ime_query_emoji(ImeEngine* eng, const char* query,
                            int max_results, ImeCandidate* out) {
    if (!eng || !query || !*query || max_results <= 0 || !out) return 0;
    return eng->emoji.query(query, max_results, out);
}

IME_API void ime_break_context(ImeEngine* eng) {
    if (!eng) return;
    eng->last_word.clear();
}

IME_API const char* ime_last_error(void) {
    return g_last_error.c_str();
}

IME_API void ime_close(ImeEngine* eng) {
    if (eng && eng->reranker) {
        NeuralRerankClose(eng->reranker);
        eng->reranker = nullptr;
    }
    delete eng;
}

}  // extern "C"

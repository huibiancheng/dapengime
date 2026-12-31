#include "ime_pro.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

namespace ime {
namespace {

/* 词条总量防御上限：11 个 THUOCL 词库合计约 15 万条，留足余量 */
const int kMaxTotalEntries = 1000000;

bool IsProFile(const std::string& name) {
    const std::string prefix = "pro_";
    if (name.size() <= prefix.size() + 4) return false;
    if (name.compare(0, prefix.size(), prefix) != 0) return false;
    return name.compare(name.size() - 4, 4, ".txt") == 0;
}

/* 列出目录下的 pro_*.txt（不含路径）。目录不存在/打不开返回 false。 */
bool ListProFiles(const std::string& dir, std::vector<std::string>* out) {
#ifdef _WIN32
    const std::string pattern = dir + "\\pro_*.txt";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            IsProFile(fd.cFileName)) {
            out->push_back(fd.cFileName);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return true;
#else
    DIR* d = opendir(dir.c_str());
    if (!d) return false;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        if (IsProFile(ent->d_name)) out->push_back(ent->d_name);
    }
    closedir(d);
    return true;
#endif
}

bool StatFile(const std::string& path, long long* size, long long* mtime) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    *size = static_cast<long long>(st.st_size);
    *mtime = static_cast<long long>(st.st_mtime);
    return true;
}

/* pro_<id>.txt → <id>；命名不合规返回空。 */
std::string ProIdOfName(const std::string& name) {
    const std::string prefix = "pro_";
    if (name.size() <= prefix.size() + 4) return std::string();
    if (name.compare(0, prefix.size(), prefix) != 0) return std::string();
    return name.substr(prefix.size(), name.size() - prefix.size() - 4);
}

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r'))
        --e;
    return s.substr(b, e - b);
}

bool IsPinyinKey(const std::string& s) {
    if (s.empty() || s.size() > 32) return false;
    for (char c : s) {
        if (c < 'a' || c > 'z') return false;
    }
    return true;
}

}  // namespace

bool ProDicts::LoadEnabledList() {
    enabled_.clear();
    enabled_file_exists_ = false;
    /* 反序扫描（配置/用户目录在前）：设置页把清单写在它的数据目录，
       引擎这里以找到的第一份为准；都没有 = 全禁用默认。 */
    for (auto it = dirs_.rbegin(); it != dirs_.rend(); ++it) {
        const std::string path = *it + "/pro/enabled.txt";
        std::ifstream in(path.c_str(), std::ios::binary);
        if (!in) continue;
        enabled_file_exists_ = true;
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::string id = Trim(line);
            if (id.empty() || id[0] == '#') continue;
            enabled_[id] = true;
        }
        return true;
    }
    return false;
}

bool ProDicts::IsEnabled(const std::string& id) const {
    /* 清单文件不存在 = 全部禁用（默认行为，opt-in：用户要在设置页
       显式勾选才启用）。清单存在时只加载列出的 id。 */
    if (!enabled_file_exists_) return false;
    return enabled_.find(id) != enabled_.end();
}

int ProDicts::load_all() {
    by_pinyin_.clear();
    entry_count_ = 0;
    sigs_.clear();
    LoadEnabledList();

    for (const std::string& base : dirs_) {
        const std::string pro_dir = base + "/pro";
        std::vector<std::string> names;
        if (!ListProFiles(pro_dir, &names)) continue;
        std::sort(names.begin(), names.end());

        for (const std::string& name : names) {
            /* 启用清单过滤：清单存在时只加载列出的词库。
               签名照记（含被跳过的文件），这样取消勾选 → 清单变 →
               ensure_fresh 能感知；反之重新勾选也能感知。 */
            const bool on = IsEnabled(ProIdOfName(name));
            const std::string path = pro_dir + "/" + name;
            long long sz = 0, mt = 0;
            if (!StatFile(path, &sz, &mt)) continue;
            sigs_.emplace_back(path, std::make_pair(sz, mt));
            if (!on) continue;

            std::ifstream in(path.c_str(), std::ios::binary);
            if (!in) continue;
            std::string line;
            int guard = 0;
            while (std::getline(in, line) && ++guard < 400000) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                const size_t t1 = line.find('\t');
                if (t1 == std::string::npos) continue;
                const size_t t2 = line.find('\t', t1 + 1);
                if (t2 == std::string::npos) continue;
                const std::string py = Trim(line.substr(0, t1));
                const std::string word = Trim(line.substr(t1 + 1, t2 - t1 - 1));
                const std::string wtext = Trim(line.substr(t2 + 1));
                if (!IsPinyinKey(py) || word.empty()) continue;
                const float weight = static_cast<float>(std::atof(wtext.c_str()));
                if (!(weight > 0.0f) || !std::isfinite(weight)) continue;
                if (entry_count_ >= kMaxTotalEntries) break;
                by_pinyin_[py].push_back(Entry{word, weight});
                ++entry_count_;
            }
        }
    }

    /* 每个拼音键内按权重降序；重复的 拼音+词 去重留大 */
    int total = 0;
    for (auto& kv : by_pinyin_) {
        std::vector<Entry>& v = kv.second;
        std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) {
            if (a.weight != b.weight) return a.weight > b.weight;
            return a.word < b.word;
        });
        std::vector<Entry> uniq;
        uniq.reserve(v.size());
        for (const Entry& e : v) {
            if (!uniq.empty() && uniq.back().word == e.word) continue;
            uniq.push_back(e);
        }
        total += static_cast<int>(uniq.size());
        v.swap(uniq);
    }
    entry_count_ = total;
    /* 启用清单文件也纳入签名：内容/存在性一变，下次 ensure_fresh 就重载。
       各目录都收；一个都不存在时记一个固定哨兵占位。enabled_sigs_ 单独留
       一份，供 ensure_fresh_throttled 每次廉价比对勾选变化。 */
    enabled_sigs_ = CollectEnabledSigs();
    sigs_.insert(sigs_.end(), enabled_sigs_.begin(), enabled_sigs_.end());
    std::sort(sigs_.begin(), sigs_.end());
    return entry_count_;
}

std::vector<std::pair<std::string, std::pair<long long, long long>>>
ProDicts::CollectEnabledSigs() const {
    std::vector<std::pair<std::string, std::pair<long long, long long>>> cur;
    bool any_enabled_file = false;
    for (const std::string& base : dirs_) {
        const std::string ep = base + "/pro/enabled.txt";
        long long sz = 0, mt = 0;
        if (StatFile(ep, &sz, &mt)) {
            cur.emplace_back(ep, std::make_pair(sz, mt));
            any_enabled_file = true;
        }
    }
    if (!any_enabled_file && !dirs_.empty()) {
        cur.emplace_back(dirs_.front() + "/pro/enabled.txt\0(absent)",
                         std::make_pair(-1LL, -1LL));
    }
    std::sort(cur.begin(), cur.end());
    return cur;
}

void ProDicts::ensure_fresh() {
    if (dirs_.empty()) return;

    /* 先收当前文件签名；与上次一致就直接返回（常见路径：目录不存在，
       只有两三次失败的 stat）。被取消勾选跳过的文件也收——它们的存在性
       变化同样要触发重载。 */
    std::vector<std::pair<std::string, std::pair<long long, long long>>> cur;
    for (const std::string& base : dirs_) {
        const std::string pro_dir = base + "/pro";
        std::vector<std::string> names;
        if (!ListProFiles(pro_dir, &names)) continue;
        for (const std::string& name : names) {
            const std::string path = pro_dir + "/" + name;
            long long sz = 0, mt = 0;
            if (!StatFile(path, &sz, &mt)) continue;
            cur.emplace_back(path, std::make_pair(sz, mt));
        }
    }
    /* 启用清单文件的存在性/内容变化也要被感知：各目录都收，
       一个都不存在时记与 load_all 相同的哨兵。 */
    bool any_enabled_file = false;
    for (const std::string& base : dirs_) {
        const std::string ep = base + "/pro/enabled.txt";
        long long sz = 0, mt = 0;
        if (StatFile(ep, &sz, &mt)) {
            cur.emplace_back(ep, std::make_pair(sz, mt));
            any_enabled_file = true;
        }
    }
    if (!any_enabled_file && !dirs_.empty()) {
        cur.emplace_back(dirs_.front() + "/pro/enabled.txt\0(absent)",
                         std::make_pair(-1LL, -1LL));
    }
    std::sort(cur.begin(), cur.end());
    if (cur == sigs_) return;
    load_all();
}

void ProDicts::ensure_fresh_throttled() {
    if (dirs_.empty()) return;

    /* 1) 启用清单：便宜（每目录一次 stat），且是用户常在设置页 toggled 的。
       每次都比对，一变就全量重载——勾选/取消即时生效，不打折。 */
    if (CollectEnabledSigs() != enabled_sigs_) {
        ensure_fresh();
        last_fresh_check_ = std::chrono::steady_clock::now();
        fresh_checked_ = true;
        return;
    }

    /* 2) pro 文件目录扫描：贵（opendir/readdir + 逐文件 stat），整句 DP 每
       条边都调一次就是风暴。它只在新词库下载时才变，放进窗口节流，下载最多
       晚一拍生效，用户无感。 */
    static const std::chrono::milliseconds window = []() {
        const char* v = std::getenv("DAPENG_PRO_FRESH_MS");
        long long ms = (v && *v) ? std::atoll(v) : 150;
        if (ms < 0) ms = 0;
        return std::chrono::milliseconds(ms);
    }();
    const auto now = std::chrono::steady_clock::now();
    if (fresh_checked_ && now - last_fresh_check_ < window) return;
    last_fresh_check_ = now;
    fresh_checked_ = true;
    ensure_fresh();
}

int ProDicts::Exact(const std::string& pinyin,
                    std::vector<std::pair<std::string, float>>* out) const {
    if (!out) return 0;
    out->clear();   /* 输出语义：清空后填入，调用方可以安全复用同一个向量 */
    if (pinyin.empty()) return 0;
    const auto it = by_pinyin_.find(pinyin);
    if (it == by_pinyin_.end()) return 0;
    out->reserve(it->second.size());
    for (const Entry& e : it->second) {
        out->emplace_back(e.word, e.weight);
    }
    return static_cast<int>(out->size());
}

}  // namespace ime
#include "ime_pro.h"

#include <algorithm>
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

int ProDicts::load_all() {
    by_pinyin_.clear();
    entry_count_ = 0;
    sigs_.clear();

    for (const std::string& base : dirs_) {
        const std::string pro_dir = base + "/pro";
        std::vector<std::string> names;
        if (!ListProFiles(pro_dir, &names)) continue;
        std::sort(names.begin(), names.end());

        for (const std::string& name : names) {
            const std::string path = pro_dir + "/" + name;
            long long sz = 0, mt = 0;
            if (!StatFile(path, &sz, &mt)) continue;
            sigs_.emplace_back(path, std::make_pair(sz, mt));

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
    std::sort(sigs_.begin(), sigs_.end());
    return entry_count_;
}

void ProDicts::ensure_fresh() {
    if (dirs_.empty()) return;

    /* 先收当前文件签名；与上次一致就直接返回（常见路径：目录不存在，
       只有两三次失败的 stat） */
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
    std::sort(cur.begin(), cur.end());
    if (cur == sigs_) return;
    load_all();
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
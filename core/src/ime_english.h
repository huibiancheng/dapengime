#ifndef DAPENGIME_IME_ENGLISH_H
#define DAPENGIME_IME_ENGLISH_H

#include <cstdint>
#include <string>
#include <vector>

#include "ime_core.h"

namespace ime {

/* 英文词库索引：与候选表同目录的 eng.bin，构建工具见 tools/build_eng.cpp。
   可选文件：缺失时 query 恒返回 0，英文候选自动关闭（用户没下载英文词库）。
   ensure_fresh 每次查询核对一次文件存在性与大小/修改时间，
   新下载好的 eng.bin 不用重启输入法即时生效。
   注意：load / ensure_fresh / query 必须在引擎 api_mutex 内调用（同其他引擎状态）。 */
class EngIndex {
public:
    /* 记录路径（文件可以还不存在），之后 ensure_fresh 会自己发现它 */
    void set_path(const std::string& path) {
        paths_.clear();
        if (!path.empty()) paths_.push_back(path);
    }
    /* 多候选路径：按顺序取第一个存在的加载（桌面端用户数据目录里的
       按需下载版优先，系统词典目录里的预装版兜底）。 */
    void set_paths(const std::vector<std::string>& paths) { paths_ = paths; }
    /* 当前生效文件；没加载过时返回第一个候选（可能还不存在） */
    const std::string& path() const {
        if (active_ >= 0 && (size_t)active_ < paths_.size()) return paths_[active_];
        static const std::string kEmpty;
        return paths_.empty() ? kEmpty : paths_[0];
    }

    /* 解析 eng.bin 进内存；失败/缺失返回 false 并清空（功能自动关） */
    bool load(const std::string& path);
    /* 按 paths_ 优先级逐个尝试，第一个装得上的生效；都装不上返回 false */
    bool load();

    bool ready() const { return !words_.empty(); }

    /* 核对 path_ 文件的存在与大小/修改时间，变化则重载或停用 */
    void ensure_fresh();

    /* 前缀匹配（输入纯小写 a-z；内部再兜底转小写、拒非字母）。
       返回按词频降序的候选；pinyin_len = min(词长, 输入长)，
       weight = 10000 + log10(每百万词频)*100 - 30（比中文词典低一档，
       同屏时中文优先；纯英文输入不受影响）。 */
    int query(const char* prefix, int max_results, ImeCandidate* out) const;

    /* 整词精确查找：词库收录该词返回 true；freq 非空时带出每百万词频。
       供「句内嵌英文」扫描输入里的英文词用（words_ 升序，二分 O(log n)）。 */
    bool HasWord(const std::string& word, uint32_t* freq = nullptr) const;

private:
    struct Entry {
        std::string word;      /* 纯小写 a-z，全表升序 */
        uint32_t per_million;  /* 每百万词频 */
    };

    static bool StatPath(const std::string& path, long long* size,
                         long long* mtime);

    /* 载入单个候选路径；成功记 active_。load(path) 与多路径 ensure_fresh 共用 */
    bool LoadOne(const std::string& path, int idx);

    std::vector<std::string> paths_;
    int active_ = -1;          /* paths_ 中当前生效的下标，-1 = 未加载 */
    std::vector<Entry> words_;   /* 按单词升序，二分找前缀区间 */
    bool loaded_ = false;
    long long stat_size_ = -1;
    long long stat_mtime_ = -1;
};

}  // namespace ime

#endif
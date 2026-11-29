#ifndef IME_USER_TRIE_H
#define IME_USER_TRIE_H

/*
 * 用户词库：双数组 Trie（Double-Array Trie）
 *
 * 为什么不用 hash：hash 无法前缀遍历，用户学过的词无法参与"按字数前缀匹配"；
 * 且持久化只能无限追加日志重放，用久了启动变慢。
 *
 * 内存布局（三层解耦）：
 *   DatUnit[]    结构层（12 B/槽）—— 只在插入新拼音键时变动
 *   Entry[]      权重侧表（16 B/条）—— 改权重只改一个 float，O(1)
 *   pool_        词池（UTF-8）—— 按偏移寻址，避免每条 record 重复存词
 *
 * 持久化：快照 + WAL
 *   xxx.dat  [header][DatUnit × cap][uint32 n][Entry × n][uint32 ps][pool]
 *   xxx.txt  每行 "拼音\t词\t次数"（沿用旧格式，可直接当 WAL 重放）
 *
 * 设计取舍：插入时不做 Darts 那样的全局最优节点搬迁，只用单调递增的 base
 * 游标找空位。因为节点只增不删，失败过的 base 永远失败，单调扫描是安全的，
 * 代价是数组稀疏（约 3-5 倍）——用户词库万级规模下完全可接受。
 */

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace ime {

struct UserHit {
    std::string pinyin;
    std::string word;
    float count;
};

struct UserTrieOptions {
    /* 日志累积多少条后整理成快照。0 = 从不自动整理 */
    int compact_threshold = 2000;
    /* 初始槽位数，按 2 的幂增长 */
    int initial_capacity = 4096;
};

class UserTrie {
public:
    UserTrie();
    ~UserTrie();

    UserTrie(const UserTrie&) = delete;
    UserTrie& operator=(const UserTrie&) = delete;

    /* 打开：先加载 .dat 快照，再重放 .log。两个文件都不存在视为空词库 */
    bool Open(const std::string& dat_path, const std::string& log_path,
              const UserTrieOptions& opt = UserTrieOptions());

    /* 学习一次选词：同 (拼音, 词) 累加 count，否则新建 */
    void Add(const std::string& pinyin, const std::string& word, float delta);

    /* 精确：该拼音键下的全部候选 */
    void Exact(const std::string& pinyin, std::vector<UserHit>& out) const;

    /* 前缀：所有以 pinyin 为前缀的键的候选（DFS，结果有序） */
    void Prefix(const std::string& pinyin, std::vector<UserHit>& out) const;

    /* 立刻落盘快照并清空日志 */
    bool Save();

    /* 条目数 / 节点数 / 槽位数 / 内存估算字节数 */
    size_t EntryCount() const { return words_.size(); }
    size_t NodeCount() const { return used_; }
    size_t SlotCount() const { return u_.size(); }
    size_t MemoryBytes() const;

    /* 待整理的日志条数 */
    int PendingLog() const { return pending_; }

private:
    struct DatUnit {
        int32_t base;    /* 0 = 无子节点；>0 = 子节点基址，转移 t = base + c */
        int32_t check;   /* 0 = 空闲；-1 = 根；>0 = 父状态 + 1 */
        int32_t term;    /* -1 = 非终态；>=0 = 候选链表头（words_ 下标） */
    };

    struct Entry {
        uint32_t next;   /* 同键下一个候选，kNoNext 结尾 */
        uint32_t off;    /* 词池偏移 */
        uint16_t len;    /* UTF-8 字节数 */
        uint16_t pad;
        float    count;
    };

    static const uint32_t kNoNext = 0xFFFFFFFFu;

    void Reset();
    bool Load();
    int  ReplayLog();
    void MaybeCompact();

    int32_t Child(int32_t s, int c) const;
    int32_t Find(const std::string& key) const;
    int32_t Traverse(const char* key, size_t len, bool create);
    int32_t FindBaseFor(int32_t self, const std::vector<int>& labels,
                        int32_t forbid_state);
    bool Relocate(int32_t s, int32_t must_free);
    bool Grow();
    void Dfs(int32_t s, std::string& cur, std::vector<UserHit>& out) const;
    std::string WordOf(const Entry& e) const;

    std::vector<DatUnit> u_;
    std::vector<Entry>   words_;
    std::string          pool_;      /* 用 string 当连续字节缓冲 */

    std::string dat_path_;
    std::string log_path_;
    std::ofstream log_out_;   /* 常驻句柄：每次选词都开/关文件会拖慢 learn */
    UserTrieOptions opt_;

    int32_t used_ = 0;      /* 已占用槽位数（不含根） */
    int32_t cursor_ = 1;    /* 单调递增的 base 搜索游标 */
    int     pending_ = 0;   /* 自上次快照以来新增的日志条数 */
    bool    replaying_ = false;
};

}  // namespace ime

#endif /* IME_USER_TRIE_H */

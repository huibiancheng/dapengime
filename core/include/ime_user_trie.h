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
 *   xxx.txt  每行 "拼音\t词\t次数\t事件日"（事件日 = 选词当天的 Unix 天数，
 *            供时间衰减在重启重放后恢复 last_day；旧的 3 列无日期行也兼容——
 *            重放不重置已有条目的 last_day，新条目按今天兜底）
 *
 * 启动时 .dat 直接 mmap 只读，查询走映射，零拷贝；
 * 只有真正写入（学习新词）或需要重放 WAL 时才拷进可写数组。
 * 快照落盘成功后立即截断 WAL，因此每次启动只重放"上次整理之后"的增量；
 * 迁移场景（老 user.txt 很长）在打开时一次整理掉，不会反复重放。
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
    /* 上次使用日（Unix 天数，= time(nullptr)/86400）。0 = 旧库未记录/未知，
       调用方按"今天用过"处理（age=0），不惩罚。用于时间衰减：久不用的词
       有效次数按 age 衰减，避免旧学习长期置顶。存在 Entry.pad 里。 */
    uint16_t last_day = 0;
};

struct UserTrieOptions {
    /* 日志累积多少条后整理成快照。0 = 从不自动整理 */
    int compact_threshold = 200;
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
    size_t EntryCount() const { return (size_t)WSize(); }
    size_t NodeCount() const { return used_; }
    size_t SlotCount() const { return (size_t)USize(); }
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
        uint16_t pad;    /* 上次使用日（Unix 天数低 16 位）。旧字段是纯 padding，
                            现复用存 last_day：2026 年约 2 万天，远小于 65535（2149 年
                            才回绕）。0 = 旧库未记录，查询/迁移时按"今天"补。 */
        float    count;
    };

    static const uint32_t kNoNext = 0xFFFFFFFFu;

    void Reset();
    bool LoadSnapshot();
    bool Materialize();
    void UnmapSnapshot();
    int  ReplayLog();
    void MaybeCompact();
    /* 带事件日的写入：day = 选词事件发生时的 Unix 天数（WAL 第 4 列）。
       day=0 表示日期未知（旧版无日期列的 WAL）：已有条目保持原 pad 不动
       （快照里的已知日期比"重置为重放日"更接近真相，否则遗忘曲线在整理
       前被冻结），新条目按今天兜底。Add() 是活写入口，恒传今天。 */
    void AddDay(const std::string& pinyin, const std::string& word,
                float delta, uint16_t day);

    /* 只读访问：有快照映射时读映射，否则读可写数组 */
    const DatUnit* U() const { return snap_ ? snap_u_ : u_.data(); }
    int32_t USize() const { return snap_ ? (int32_t)snap_u_n_ : (int32_t)u_.size(); }
    const Entry* W() const { return snap_ ? snap_w_ : words_.data(); }
    int32_t WSize() const { return snap_ ? (int32_t)snap_w_n_ : (int32_t)words_.size(); }
    const char* Pool() const { return snap_ ? snap_pool_ : pool_.data(); }
    size_t PoolSize() const { return snap_ ? snap_pool_n_ : pool_.size(); }

    int32_t Child(int32_t s, int c) const;
    int32_t Find(const std::string& key) const;
    int32_t Traverse(const char* key, size_t len, bool create);
    int32_t FindBaseFor(int32_t self, const std::vector<int>& labels,
                        int32_t forbid_state);
    bool Relocate(int32_t s, int32_t must_free, int extra_label = 0);
    bool Grow();
    /* 迭代式前缀遍历（显式栈，防损坏快照成环时递归栈溢出）；
       visited 为总访问节点预算计数，见 ime_user_trie.cpp 的 kMaxDfsVisits。 */
    void Dfs(int32_t s, std::string& cur, std::vector<UserHit>& out,
             int32_t* visited) const;
    std::string WordOf(const Entry& e) const;

    std::vector<DatUnit> u_;
    std::vector<Entry>   words_;
    std::string          pool_;      /* 用 string 当连续字节缓冲 */

    /* 快照只读映射（未写入前保持有效，避免启动时 memcpy 整个词库） */
    const DatUnit* snap_u_ = nullptr;
    int32_t        snap_u_n_ = 0;
    const Entry*   snap_w_ = nullptr;
    int32_t        snap_w_n_ = 0;
    const char*    snap_pool_ = nullptr;
    size_t         snap_pool_n_ = 0;
    void*          snap_map_ = nullptr;
    size_t         snap_map_size_ = 0;
    bool           snap_ = false;
    /* 快照已消费的 WAL 字节数 */
    uint32_t       log_consumed_ = 0;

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

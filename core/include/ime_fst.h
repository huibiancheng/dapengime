#ifndef IME_FST_H
#define IME_FST_H

/*
 * 不可变最小 DFA（DAWG）词典 - v2
 *
 * 关键设计：FST 只存结构 (is_final + 转移)，不存 value。
 * 因为每个词的候选表偏移都不同，若把 value 放终止态，
 * 终止态签名就不同，DAWG 无法合并（压缩率 0%）。
 * v2 把 value 移到独立的排序 key 数组，查询时重建 key 二分查找，
 * 实测压缩率 75.9%（117 万节点 -> 28 万状态）。
 *
 * 磁盘格式（小端，全相对偏移，可 mmap）：
 *
 *   base.fst:
 *     [FstHeader 24B]
 *       magic='IMEF', version=2, num_states, num_arcs, start_state, reserved
 *     [FstState 12B] x num_states
 *       arcs_begin:u32, arcs_count:u32, is_final:u32
 *     [FstArc 8B] x num_arcs
 *       label:u8, pad:3, target:u32
 *
 *   keys.bin:
 *     v2（当前）: magic='IKEY', version=1, hash_cap, count,
 *                 [u32 slots[hash_cap]]   开放寻址，0=空，否则 key 下标+1
 *                 [u32 offsets[count]]    按 key 字典序，指向 blob
 *                 [blob] 每项:
 *                   [u16 key_len][key bytes][u64 value=候选表偏移]
 *     v1（旧文件，仍可打开）:
 *                 [u32 count][u32 offsets[count]][blob]
 *
 * 哈希槽在构建期算好落盘，启动时 mmap 后直接查，不必再花几十毫秒重建。
 * 两份文件都可用 mmap 只读映射，无需字节序转换。
 */

#include <cstdint>
#include <string>
#include <vector>
#include <map>

namespace ime {

struct FstHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t num_states;
    uint32_t num_arcs;
    uint32_t start_state;
    uint32_t reserved;
};

struct FstState {
    uint32_t arcs_begin;
    uint32_t arcs_count;
    uint32_t is_final;
};

struct FstArc {
    uint8_t  label;
    uint8_t  _pad[3];
    uint32_t target;
};

static const uint32_t kFstMagic   = 0x46454D49u;  // 'IMEF'
static const uint32_t kFstVersion = 2u;
static const uint32_t kKeysMagic  = 0x59454B49u;  // 'IKEY'
static const uint32_t kKeysVersion = 1u;

/* ------------------------------------------------------------------ */
/* 构建期：可变 trie -> 最小化 DFA                                      */
/* ------------------------------------------------------------------ */

struct BuildNode {
    std::map<uint8_t, int> arcs;
    bool is_final = false;
};

class FstBuilder {
public:
    void insert(const std::string& key);
    bool save(const char* fst_path, const char* keys_path,
              const std::vector<std::pair<std::string, uint64_t>>& values);
    size_t state_count() const { return nodes_.size(); }

private:
    std::vector<BuildNode> nodes_{ BuildNode{} };

    struct MinResult {
        std::vector<FstState> states;
        std::vector<FstArc>   arcs;
        uint32_t              start;
    };
    MinResult minimize() const;
};

/* ------------------------------------------------------------------ */
/* 运行期：只读访问（mmap 或普通内存）                                  */
/* ------------------------------------------------------------------ */

struct QueryResult {
    uint64_t value;      // 候选表偏移
    int      edit_dist;  // 模糊查询的编辑距离，其它模式为 0
    std::string key;     // 命中的拼音键（模糊查询用，用于键盘距离排序）
};

class FstReader {
public:
    /* 同时打开 base.fst 与 keys.bin；失败返回 false */
    bool open(const char* fst_path, const char* keys_path);
    bool open_memory(const void* fst_data, size_t fst_size,
                     const void* keys_data, size_t keys_size);

    ~FstReader();

    bool exact(const std::string& key, uint64_t* out_value) const;
    void prefix(const std::string& key, std::vector<QueryResult>* out) const;
    void fuzzy(const std::string& key, int max_edit,
               std::vector<QueryResult>* out) const;

    bool valid() const { return header_ != nullptr && key_count_ > 0; }
    size_t state_count() const { return header_ ? header_->num_states : 0; }

private:
    /* FST 映射 */
    const void*      mapped_ = nullptr;
    size_t           mapped_size_ = 0;
    const FstHeader* header_ = nullptr;
    const FstState*  states_ = nullptr;
    const FstArc*    arcs_ = nullptr;
    bool             owns_mapping_ = false;

    /* KeyIndex 映射 */
    const void*      keys_base_ = nullptr;
    size_t           keys_size_ = 0;
    uint32_t         key_count_ = 0;
    const uint32_t*  key_offsets_ = nullptr;
    const char*      key_blob_ = nullptr;
    bool             owns_keys_ = false;

    void reset();
    const FstState* state(uint32_t id) const;
    const FstArc*   arc(uint32_t idx) const;

    /* key -> value，未找到返回 0。优先走运行期 hash 索引，索引未建时退回二分 */
    uint64_t lookup(const std::string& key) const;
    uint64_t lookup_binary(const std::string& key) const;

    /* open() 成功后建 60 万条 key 的开放寻址索引：模糊查询里 60%+ 的时间
       花在二分上（每次 20 次随机内存访问），换 O(1) 后单次只要一次探测。 */
    void build_key_index();

    /* hash 索引：槽存 key 下标+1，0 表示空；线性探测。
       v2 keys.bin 直接 mmap 槽数组（hash_slots_ptr_），旧格式才在内存里建。 */
    std::vector<uint32_t> hash_slots_;
    const uint32_t*       hash_slots_ptr_ = nullptr;
    uint32_t              hash_mask_ = 0;
    /* 从 key_offsets_[i] 取 key 字符串 */
    std::string key_at(uint32_t i) const;

    bool walk(const std::string& key, uint32_t* out_state) const;

    /* DFS 收集子树内所有终止态的完整 key */
    void collect(uint32_t node, const std::string& path,
                 std::vector<std::string>* out) const;

    /* 模糊匹配的 Levenshtein DFS：dp[depth][j] 存放"走到当前深度、匹配前 j 个
     * 字符"的最小编辑距离。逐层写自己的行，天然支持回溯，无需拷贝向量。 */
    void fuzzy_walk(int depth, uint32_t node, uint8_t (*dp)[40],
                    const std::string& key, std::string& path,
                    int m, int k, std::vector<QueryResult>* out) const;
};

}  // namespace ime

#endif /* IME_FST_H */

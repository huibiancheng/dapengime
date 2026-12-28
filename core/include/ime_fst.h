#ifndef IME_FST_H
#define IME_FST_H

/*
 * 不可变最小 DFA（DAWG）词典 - v3
 *
 * 关键设计：FST 只存结构 (is_final + 转移)，不存 value。
 * 因为每个词的候选表偏移都不同，若把 value 放终止态，
 * 终止态签名就不同，DAWG 无法合并（压缩率 0%）。
 * v2 把 value 移到独立的排序 key 数组，查询时重建 key 二分查找，
 * 实测压缩率 75.9%（117 万节点 -> 28 万状态）。
 *
 * v3 在 v2 的布局上做紧凑化（读端仍兼容 v2/v1 旧文件）：
 *   base.fst: 状态由 12B 拆成 begin:u32[] + flags:u16[]（bit15=is_final，
 *             低 15 位=arcs_count）；弧由 8B 拆成 target:u32[] + label:u8[]，
 *             去掉 3 字节对齐 padding。
 *   keys.bin: 哈希槽容量从 1.5n 取 2 的幂改为 4/3·n 取模（不浪费近一半槽）；
 *             key 按 16 条一块前缀压缩（共享前缀只存增量）；value 由 u64 降 u32。
 *
 * 磁盘格式（小端，全相对偏移，可 mmap）：
 *
 *   base.fst:
 *     [FstHeader 24B]
 *       magic='IMEF', version=3, num_states, num_arcs, start_state, reserved
 *     [u32 state_begin[num_states]]
 *     [u16 state_flags[num_states]]   bit15=is_final, 低 15 位=arcs_count
 *     [u32 arc_target[num_arcs]]
 *     [u8  arc_label[num_arcs]]
 *     [可选] 高频前缀索引 IPFX（header.reserved 指向其起点；0=无）：
 *           头部 [magic 'IPFX'][version=1][count][reserved]
 *           [u32 offsets[count]]（相对索引起点，条目按前缀字典序）
 *           条目 [u8 prefix_len][prefix bytes][u8 n][u32 候选偏移 x n]
 *     （version=2 旧布局：[FstState 12B] x N + [FstArc 8B] x M，仍可读）
 *
 *   keys.bin:
 *     v3（当前）: magic='IKEY', version=3, n, cap, block_size, nblocks,
 *                 [u32 slots[cap]]            开放寻址，0=空，否则 key 下标+1
 *                 [u32 block_offsets[nblocks]] 每块（16 条 key）在 blob 中的偏移
 *                 [blob] 每块内:
 *                   [u8 prefix_len][u8 suffix_len][suffix bytes][u32 value]
 *     旧 IKEY v1: magic='IKEY', version=1, hash_cap(2 的幂), count,
 *                 [u32 slots[hash_cap]][u32 offsets[count]]
 *                 [blob] 每项 [u16 key_len][key bytes][u64 value]
 *     更旧 v1:    无 magic，[u32 count][u32 offsets[count]][blob]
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

/* v2 旧布局的定长记录（构建期中间结果仍用） */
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
static const uint32_t kFstVersionV2 = 2u;         // 旧布局（只读兼容）
static const uint32_t kFstVersion = 3u;           // 当前写出布局
static const uint32_t kPrefixMagic = 0x58465049u;  // 'IPFX' 高频前缀索引（可选段）
static const uint32_t kPrefixVersion = 1u;
static const uint32_t kKeysMagic  = 0x59454B49u;  // 'IKEY'
static const uint32_t kKeysVersion = 3u;          // IKEY 内部版本（v1 指旧的 1.5n 幂次槽布局）
static const uint32_t kKeysVersionLegacy = 1u;
static const uint32_t kKeysBlockSize = 16u;       // v3 每个前缀压缩块容纳的 key 数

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
    /* values 必须按 key 字典序。传入 best_weights / single_weights（与 values
       等长）时，额外把高频前缀索引（IPFX）追加到 base.fst 尾部；不传则只写
       FST 主体，读端自动退回遍历子树 + 上限兜底。 */
    bool save(const char* fst_path, const char* keys_path,
              const std::vector<std::pair<std::string, uint64_t>>& values,
              const std::vector<float>* best_weights = nullptr,
              const std::vector<float>* single_weights = nullptr);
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
    /* 前缀查询：高扇出前缀（base.fst 里带 IPFX 索引时）直接返回构建期
       截断好的高频 key；其余前缀才遍历 FST 子树（带 4096 key 上限兜底）。 */
    void prefix(const std::string& key, std::vector<QueryResult>* out) const;
    /* 模糊查询：Levenshtein DFS 带节点访问预算，极端长串不会无限膨胀 */
    void fuzzy(const std::string& key, int max_edit,
               std::vector<QueryResult>* out) const;

    bool valid() const { return header_ != nullptr && key_count_ > 0; }
    size_t state_count() const { return header_ ? header_->num_states : 0; }
    uint32_t key_count() const { return key_count_; }

    /* 按下标（按 key 字典序）取 key 字符串与 value；越界返回 false。
       给简拼索引 v3 按 key 下标回查拼音和候选块偏移用。 */
    bool key_at_index(uint32_t i, std::string* out_key, uint64_t* out_value) const;
    /* 同上，但 key 写进调用方的栈上缓冲区（容量至少 256），零分配 */
    bool key_at_buffer(uint32_t i, char* buf, size_t cap, uint16_t* out_len,
                       uint64_t* out_value) const {
        return key_decode(i, buf, cap, out_len, out_value);
    }

private:
    /* FST 映射 */
    const void*      mapped_ = nullptr;
    size_t           mapped_size_ = 0;
    const FstHeader* header_ = nullptr;
    bool             fst_v3_ = false;
    /* v2 布局 */
    const FstState*  states_ = nullptr;
    const FstArc*    arcs_ = nullptr;
    /* v3 布局（分列数组） */
    const uint32_t*  v3_begin_ = nullptr;
    const uint16_t*  v3_flags_ = nullptr;
    const uint32_t*  v3_targets_ = nullptr;
    const uint8_t*   v3_labels_ = nullptr;
    bool             owns_mapping_ = false;

    /* KeyIndex 映射 */
    const void*      keys_base_ = nullptr;
    size_t           keys_size_ = 0;
    uint32_t         key_count_ = 0;
    bool             owns_keys_ = false;
    /* 旧布局（IKEY v1 / 无 magic v1）：偏移数组 + 定长 blob */
    const uint32_t*  key_offsets_ = nullptr;
    const char*      key_blob_ = nullptr;
    /* v3 布局：前缀压缩块 */
    bool             keys_v3_ = false;
    uint32_t         key_block_ = 0;
    uint32_t         key_nblocks_ = 0;
    const uint32_t*  key_block_offsets_ = nullptr;
    const char*      key_blob3_ = nullptr;

    void reset();
    /* 状态/弧访问：v2/v3 统一入口 */
    uint32_t state_begin(uint32_t id) const;
    uint32_t state_count(uint32_t id) const;
    bool     state_final(uint32_t id) const;
    uint8_t  arc_label(uint32_t idx) const;
    uint32_t arc_target(uint32_t idx) const;

    /* key -> value，未找到返回 0。优先走运行期 hash 索引，索引未建时退回二分 */
    uint64_t lookup(const std::string& key) const;
    uint64_t lookup_binary(const std::string& key) const;

    /* open() 成功后建 60 万条 key 的开放寻址索引：模糊查询里 60%+ 的时间
       花在二分上（每次 20 次随机内存访问），换 O(1) 后单次只要一次探测。 */
    void build_key_index();

    /* hash 索引：槽存 key 下标+1，0 表示空；线性探测。
       v3/v2 keys.bin 直接 mmap 槽数组（hash_slots_ptr_），旧格式才在内存里建。
       v3 槽容量不是 2 的幂，用取模；旧布局是 2 的幂用位与。 */
    std::vector<uint32_t> hash_slots_;
    const uint32_t*       hash_slots_ptr_ = nullptr;
    uint32_t              hash_mask_ = 0;
    uint32_t              hash_cap_ = 0;
    bool                  hash_mod_ = false;

    /* 取第 i 条 key 与其 value。
       v3 解码前缀块写进调用方的 buf（容量至少 256），v2/v1 直接指向 mmap。
       v2/v1 时返回的 key 指针放进 *out_ptr（不拷贝），v3 时填 *out_buf。 */
    bool key_decode(uint32_t i, char* buf, size_t cap, uint16_t* out_len,
                    uint64_t* out_value) const;

    bool walk(const std::string& key, uint32_t* out_state) const;

    /* DFS 收集子树内终止态的完整 key；max_keys>0 时提前截断 */
    void collect(uint32_t node, const std::string& path,
                 std::vector<std::string>* out, size_t max_keys = 0) const;

    /* 高频前缀索引（IPFX）：命中返回 true 并直接填入候选表偏移 */
    bool prefix_index_lookup(const std::string& key,
                             std::vector<QueryResult>* out) const;
    const char* prefix_index_ = nullptr;   /* 指向 IPFX 头部 */
    uint32_t    prefix_count_ = 0;

    /* 模糊匹配的 Levenshtein DFS：dp[depth][j] 存放"走到当前深度、匹配前 j 个
     * 字符"的最小编辑距离。逐层写自己的行，天然支持回溯，无需拷贝向量。 */
    void fuzzy_walk(int depth, uint32_t node, uint8_t (*dp)[40],
                    const std::string& key, std::string& path,
                    int m, int k, std::vector<QueryResult>* out,
                    uint32_t* budget) const;
};

}  // namespace ime

#endif /* IME_FST_H */

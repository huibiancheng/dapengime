#include "ime_user_trie.h"
#include "ime_filemap.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <utility>

#ifdef _WIN32
#  include <io.h>
#  include <windows.h>
#else
#  include <unistd.h>
#endif

namespace ime {
namespace {

const uint32_t kDatMagic = 0x54414455u;  /* 'UDAT' */
const uint32_t kDatVersion = 2;          /* v2：表头 5 个 u32（第 5 个预留给 WAL 偏移） */
const uint32_t kDatVersionOld = 1;
/* 标签：1..26 = a-z，27..36 = 0-9。九宫格的键是数字串，必须有自己的
   分支；旧版数字返回 0 被跳过，所有数字键都落到根节点 u_[0] 互相污染。 */
const int      kAlphabet = 36;
const size_t   kMaxSlots = (size_t)1 << 26;
/* 损坏快照遍历预算：双数组的子指针 / term 链可能被坏数据造成环或互指。
   合法拼音键最长几十字母、用户词库万级规模，这些预算对正常数据永不触发，
   但保证坏文件不会无限递归/组合爆炸（Dfs 访问总数）或死循环（term 链步数）。 */
const int32_t  kMaxDfsVisits = 1 << 20;        /* 一次 Prefix 遍历的节点访问上限 */
const int32_t  kMaxTermChainSteps = 1 << 16;   /* 单个键 term 链的步数上限 */

inline int Label(char ch) {
    /* a-z → 1..26，0-9 → 27..36，其余字符由调用方忽略 */
    unsigned char c = (unsigned char)ch;
    if (c >= 'a' && c <= 'z') return (int)(c - 'a') + 1;
    if (c >= '0' && c <= '9') return (int)(c - '0') + 27;
    return 0;
}

/* 标签还原成字符，Dfs 重建键时用 */
inline char LabelChar(int c) {
    if (c >= 1 && c <= 26) return (char)('a' + c - 1);
    if (c >= 27 && c <= 36) return (char)('0' + c - 27);
    return 0;
}

/* 只保留 a-z 与 0-9，与 Traverse 的过滤规则保持一致 */
std::string CleanKey(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(c);
    }
    return out;
}

/* 当前"天"计数（Unix 天数）。存进 Entry.pad 做时间衰减的"上次使用日"。
   2026 年约 2 万天，uint16 到 2149 年才回绕；衰减计算按差值，回绕无关紧要。 */
inline uint16_t TodayDay() {
    return (uint16_t)(std::time(nullptr) / 86400);
}

/* 用户词必须是合法的 CJK 字符串。旧版本或断电写坏的半行会留下非法 UTF-8，
   经 JNI 的 NewStringUTF 一转就成了「âr」「!埪」这种乱码，还会因为次数高
   霸占候选第一位；快照里的同类脏数据也在这里一并挡掉。 */
bool IsCjkWord(const std::string& w) {
    size_t i = 0;
    while (i < w.size()) {
        unsigned char c = (unsigned char)w[i];
        uint32_t cp = 0;
        int len = 0;
        if (c < 0x80) return false;                       /* ASCII 一律不要 */
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; len = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07u; len = 4; }
        else return false;
        if (i + (size_t)len > w.size()) return false;
        for (int k = 1; k < len; ++k) {
            unsigned char cc = (unsigned char)w[i + (size_t)k];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        const bool cjk = (cp >= 0x3400 && cp <= 0x4DBF) ||   /* 扩展 A */
                         (cp >= 0x4E00 && cp <= 0x9FFF) ||   /* 基本区 */
                         (cp >= 0xF900 && cp <= 0xFAFF) ||   /* 兼容区 */
                         (cp >= 0x20000 && cp <= 0x2FA1F) || /* 扩展 B 及以后 */
                         cp == 0x3007;                       /* 〇 */
        if (!cjk) return false;
        i += (size_t)len;
    }
    return !w.empty();
}

}  // namespace

/* ------------------------------------------------------------------ */
/* 构造 / 释放                                                          */
/* ------------------------------------------------------------------ */

UserTrie::UserTrie() { Reset(); }

UserTrie::~UserTrie() { UnmapSnapshot(); }

void UserTrie::UnmapSnapshot() {
    if (snap_map_) {
        ime::UnmapFile(snap_map_, snap_map_size_);
    }
    snap_map_ = nullptr;
    snap_map_size_ = 0;
    snap_u_ = nullptr; snap_u_n_ = 0;
    snap_w_ = nullptr; snap_w_n_ = 0;
    snap_pool_ = nullptr; snap_pool_n_ = 0;
    snap_ = false;
}

void UserTrie::Reset() {
    UnmapSnapshot();
    int cap = opt_.initial_capacity > 0 ? opt_.initial_capacity : 4096;
    if (cap < 64) cap = 64;
    u_.assign((size_t)cap, DatUnit{0, 0, -1});
    u_[0] = DatUnit{0, -1, -1};   /* 根：check = -1 */
    used_ = 0;
    cursor_ = 1;
    words_.clear();
    pool_.clear();
    pending_ = 0;
    log_consumed_ = 0;
}

size_t UserTrie::MemoryBytes() const {
    return USize() * sizeof(DatUnit) + WSize() * sizeof(Entry) +
           PoolSize() + sizeof(*this);
}

std::string UserTrie::WordOf(const Entry& e) const {
    if ((size_t)e.off + (size_t)e.len > PoolSize()) return std::string();
    return std::string(Pool() + e.off, e.len);
}

/* ------------------------------------------------------------------ */
/* 结构层：转移 / 定位                                                   */
/* ------------------------------------------------------------------ */

int32_t UserTrie::Child(int32_t s, int c) const {
    const DatUnit* u = U();
    int32_t n = USize();
    if (s < 0 || s >= n) return -1;
    int32_t b = u[s].base;
    if (b <= 0) return -1;
    int32_t t = b + c;   /* c 已由调用方保证落在 1..kAlphabet（a-z / 0-9） */
    if (t <= 0 || t >= n) return -1;
    if (u[t].check != s + 1) return -1;
    return t;
}

int32_t UserTrie::Find(const std::string& key) const {
    if (key.empty()) return -1;
    int32_t s = 0;
    int valid = 0;
    for (char ch : key) {
        int c = Label(ch);
        if (c == 0) continue;
        ++valid;
        s = Child(s, c);
        if (s < 0) return -1;
    }
    /* 防呆：整串没有可编码字符（纯标点/中文等）时不能返回根节点 0，
       否则会读到挂在根上的条目。空前缀由 Prefix 单独放行。 */
    if (valid == 0) return -1;
    return s;
}

/* 为 self 找 base，使 labels 中每个 c 都能落到一个"空闲或本就属于 self"的槽。
 * forbid_state 是要让出的具体槽（Relocate 用），新 base 不得把任何子节点又
 * 放回它上面。
 * 因为节点只增不删，失败过的 base 永远失败，cursor_ 单调递增是安全的。 */
int32_t UserTrie::FindBaseFor(int32_t self, const std::vector<int>& labels,
                              int32_t forbid_state) {
    if (labels.empty()) return -1;
    for (;;) {
        int32_t limit = (int32_t)u_.size() - kAlphabet - 1;
        for (int32_t b = cursor_; b <= limit; ++b) {
            bool ok = true;
            for (int c : labels) {
                int32_t t = b + c;
                /* 子节点绝不能落到状态自己身上，否则 check 变成自引用，
                   之后每次查找都会走进死循环链路 */
                if (t == self || t == forbid_state) { ok = false; break; }
                int32_t ck = u_[t].check;
                if (ck != 0 && ck != self + 1) { ok = false; break; }
            }
            if (ok) {
                cursor_ = b;
                return b;
            }
        }
        if (!Grow()) return -1;
    }
}

bool UserTrie::Grow() {
    size_t n = u_.size() * 2;
    if (n <= (size_t)cursor_ + (size_t)kAlphabet + 2) {
        n = (size_t)cursor_ + (size_t)kAlphabet + 3;
    }
    if (n > kMaxSlots) return false;
    u_.resize(n, DatUnit{0, 0, -1});
    return true;
}

/* 把 s 的所有子节点整体搬到一个新 base，并保证 must_free 这个槽被让出来。
 * extra_label > 0 时表示马上还要在 s 下挂这个标签，新 base 要同时给
 * 它留出空位（且不能落在 s 自己身上）。先摘除全部子节点（check 清零），
 * 再找新 base，最后重放。失败回滚。 */
bool UserTrie::Relocate(int32_t s, int32_t must_free, int extra_label) {
    int32_t ob = u_[s].base;
    if (ob <= 0) {
        if (extra_label <= 0) return true;
        std::vector<int> one(1, extra_label);
        int32_t nb = FindBaseFor(s, one, must_free);
        if (nb < 0) return false;
        u_[s].base = nb;
        return true;
    }

    struct Item { int c; DatUnit unit; };
    struct Grand { int32_t state; int32_t new_parent; };

    std::vector<Item>  items;
    std::vector<int>   labels;
    for (int c = 1; c <= kAlphabet; ++c) {
        int32_t ot = ob + c;
        if (ot <= 0 || ot >= (int32_t)u_.size()) continue;
        if (u_[ot].check != s + 1) continue;
        items.push_back(Item{c, u_[ot]});
        labels.push_back(c);
    }
    if (items.empty() && extra_label <= 0) { u_[s].base = 0; return true; }
    if (extra_label > 0 &&
        std::find(labels.begin(), labels.end(), extra_label) == labels.end()) {
        labels.push_back(extra_label);
    }

    int32_t nb = FindBaseFor(s, labels, must_free);
    if (nb < 0) return false;
    if (items.empty()) { u_[s].base = nb; return true; }

    /* 必须在改动数组之前把"孙节点 → 新父位置"的关系记下来。
       重放阶段会覆盖槽位，届时再读 check 会读到已被污染的值，
       曾因此把节点 check 改到自己身上，形成自引用死链。 */
    std::vector<Grand> grands;
    for (const auto& it : items) {
        int32_t ot = ob + it.c;
        int32_t nt = nb + it.c;
        if (ot == nt) continue;
        int32_t cb = it.unit.base;      /* 用暂存值，不读即将被覆盖的数组 */
        if (cb <= 0) continue;
        for (int c2 = 1; c2 <= kAlphabet; ++c2) {
            int32_t g = cb + c2;
            if (g <= 0 || g >= (int32_t)u_.size()) continue;
            if (u_[g].check == ot + 1) grands.push_back(Grand{g, nt});
        }
    }

    for (const auto& it : items) {
        u_[ob + it.c] = DatUnit{0, 0, -1};   /* 摘除，让出旧位置 */
    }

    u_[s].base = nb;
    for (const auto& it : items) {
        int32_t nt = nb + it.c;
        u_[nt] = it.unit;
        u_[nt].check = s + 1;
    }
    for (const auto& g : grands) {
        u_[g.state].check = g.new_parent + 1;
    }
    return true;
}

int32_t UserTrie::Traverse(const char* key, size_t len, bool create) {
    if (create && !Materialize()) return -1;
    int32_t s = 0;
    int valid = 0;
    for (size_t i = 0; i < len; ++i) {
        int c = Label(key[i]);
        if (c == 0) continue;
        ++valid;

        int32_t t = Child(s, c);
        if (t >= 0) { s = t; continue; }
        if (!create) return -1;

        if (u_[s].base == 0) {
            std::vector<int> labels(1, c);
            int32_t b = FindBaseFor(s, labels, -1);
            if (b < 0) return -1;
            u_[s].base = b;
            t = b + c;
        } else {
            t = u_[s].base + c;
            if (t >= (int32_t)u_.size()) {
                if (!Grow()) return -1;
            }
            if (t == s) {
                /* 新标签的槽正好是 s 自己：把 s 的子节点整体搬走，并给 c 留位 */
                if (!Relocate(s, -1, c)) return -1;
                t = u_[s].base + c;
                if (t >= (int32_t)u_.size() || t == s || u_[t].check != 0) {
                    return -1;
                }
            } else if (u_[t].check != 0) {
                /* 位置被别人的子节点占了：把占用者整体搬走 */
                int32_t owner = u_[t].check - 1;
                if (owner < 0 || owner == s) return -1;
                if (!Relocate(owner, t)) return -1;

                /* 搬迁可能连带把当前状态 s 自己也搬走（s 正是 owner 的子节点时），
                   局部索引 s 随即指向已清空的槽。必须按已走过的 key 前缀重新定位。 */
                int32_t s2 = 0;
                for (size_t j = 0; j < i; ++j) {
                    int cc = Label(key[j]);
                    if (cc == 0) continue;
                    s2 = Child(s2, cc);
                    if (s2 < 0) return -1;
                }
                s = s2;
                t = u_[s].base + c;
                if (t >= (int32_t)u_.size() || t == s || u_[t].check != 0) {
                    return -1;
                }
            }
        }

        u_[t] = DatUnit{0, s + 1, -1};
        ++used_;
        s = t;
    }
    /* 防呆：整串没有可编码字符时拒绝写入，绝不能把词挂到根 u_[0] 上。
       旧版九宫格数字键一路跳过全部字符，所有数字键的词条都堆在根上，
       学一个 "7464486" 会让任意数字串都带出它。 */
    if (create && valid == 0) return -1;
    return s;
}

/* ------------------------------------------------------------------ */
/* 写入                                                                */
/* ------------------------------------------------------------------ */

void UserTrie::Add(const std::string& pinyin, const std::string& word,
                   float delta) {
    AddDay(pinyin, word, delta, TodayDay());
}

void UserTrie::AddDay(const std::string& pinyin, const std::string& word,
                      float delta, uint16_t day) {
    if (pinyin.empty() || word.empty() || delta == 0.0f) return;
    if (!IsCjkWord(word)) return;
    if (!Materialize()) return;

    int32_t s = Traverse(pinyin.data(), pinyin.size(), true);
    if (s < 0) return;

    bool existed = false;
    for (int32_t e = u_[s].term; e >= 0 && e < (int32_t)words_.size();
         e = (int32_t)words_[e].next) {
        const Entry& old = words_[e];
        if (old.len == word.size() && old.off + word.size() <= pool_.size() &&
            std::memcmp(pool_.data() + old.off, word.data(), word.size()) == 0) {
            words_[e].count += delta;
            if (words_[e].count < 0.0f) words_[e].count = 0.0f;
            /* 真正选词（delta>0）才刷新"上次使用日"；降级（delta<0）不算使用，
               不刷新——被改选的旧词 count 已归零，pad 是否新旧都进降级档。
               day=0（旧版无日期列的 WAL 重放）也不刷新：保留快照里的已知
               日期，比重置为重放日更接近真相——否则未达整理阈值的用户每次
               重启遗忘曲线都被冻结，压缩前永远不衰减。 */
            if (delta > 0.0f && day != 0) words_[e].pad = day;
            existed = true;
            break;
        }
    }

    if (!existed) {
        Entry ne;
        ne.next = (u_[s].term >= 0) ? (uint32_t)u_[s].term : kNoNext;
        ne.off = (uint32_t)pool_.size();
        ne.len = (uint16_t)word.size();
        /* 新词记下首次选择日，供时间衰减；日期未知按今天兜底 */
        ne.pad = (day != 0) ? day : TodayDay();
        ne.count = delta;
        pool_.append(word.data(), word.size());
        words_.push_back(ne);
        u_[s].term = (int32_t)words_.size() - 1;
    }

    if (!replaying_) {
        /* 计数累加也要落日志：原先只有"新词"才写 WAL，同一个词选第二次时
           内存里 count=2、磁盘上仍是 1，重开引擎后次数倒退回 1 ——
           "选过 2 次才算常用" 的判断就永远成立不了。

           第 4 列 = 事件日（Unix 天数）：重启重放时按真实事件日恢复
           last_day，不再把 pad 重置为重放日。旧版引擎只读前 3 列
           （atof 在 \t 处停下），向前兼容。 */
        if (log_out_.is_open()) {
            log_out_ << pinyin << '\t' << word << '\t' << delta
                     << '\t' << (int)((day != 0) ? day : TodayDay()) << '\n';
            log_out_.flush();
        }
        MaybeCompact();
    }
}

void UserTrie::MaybeCompact() {
    if (opt_.compact_threshold <= 0) return;
    if (++pending_ < opt_.compact_threshold) return;
    if (Save()) pending_ = 0;
}

/* ------------------------------------------------------------------ */
/* 查询                                                                */
/* ------------------------------------------------------------------ */

void UserTrie::Exact(const std::string& pinyin, std::vector<UserHit>& out) const {
    int32_t s = Find(pinyin);
    if (s <= 0) return;
    const DatUnit* u = U();
    if (u[s].term < 0) return;
    std::string key = CleanKey(pinyin);
    const Entry* w = W();
    int32_t wn = WSize();
    int32_t steps = 0;
    for (int32_t e = u[s].term; e >= 0 && e < wn; e = (int32_t)w[e].next) {
        if (++steps > kMaxTermChainSteps) break;   /* 损坏 term 链成环防护 */
        UserHit h;
        h.pinyin = key;
        h.word = WordOf(w[e]);
        if (!IsCjkWord(h.word)) continue;   /* 快照里的脏数据不往外给 */
        h.count = w[e].count;
        h.last_day = w[e].pad;
        out.push_back(h);
    }
}

void UserTrie::Prefix(const std::string& pinyin, std::vector<UserHit>& out) const {
    int32_t s;
    if (pinyin.empty()) {
        s = 0;                      /* 空前缀 = 遍历全库（重建声母索引用） */
    } else {
        s = Find(pinyin);
        if (s < 0) return;
    }
    std::string cur = CleanKey(pinyin);
    int32_t visited = 0;
    Dfs(s, cur, out, &visited);
}

void UserTrie::Dfs(int32_t s, std::string& cur, std::vector<UserHit>& out,
                   int32_t* visited) const {
    const DatUnit* u = U();
    int32_t un = USize();
    const Entry* w = W();
    int32_t wn = WSize();

    /* 损坏快照防御：term 链可能成环，步数预算兜底（正常键下候选远少于此）。 */
    auto emit_terms = [&](int32_t st) {
        int32_t steps = 0;
        for (int32_t e = u[st].term; e >= 0 && e < wn; e = (int32_t)w[e].next) {
            if (++steps > kMaxTermChainSteps) break;
            UserHit h;
            h.pinyin = cur;
            h.word = WordOf(w[e]);
            if (!IsCjkWord(h.word)) continue;   /* 快照里的脏数据不往外给 */
            h.count = w[e].count;
            h.last_day = w[e].pad;
            out.push_back(h);
        }
    };

    /* 根节点不该挂词条：旧版本九宫格把数字键都学到根上，这里一律不再吐出 */
    if (s != 0) emit_terms(s);

    /* 迭代式深度优先：显式栈代替递归。损坏快照的子指针环在递归版会栈溢出，
       改显式栈后遍历只受 kMaxDfsVisits 总预算约束——合法数据（键长几十字
       母、词库万级规模）永不触顶。栈帧 = (状态, 下一个待展开的孩子标签)。 */
    std::vector<std::pair<int32_t, int>> stack;
    stack.push_back(std::make_pair(s, 1));
    while (!stack.empty() && *visited < kMaxDfsVisits) {
        std::pair<int32_t, int>& top = stack.back();
        const int32_t b = u[top.first].base;
        if (b <= 0 || b >= un || top.second > kAlphabet) {
            stack.pop_back();
            if (!cur.empty()) cur.pop_back();
            continue;
        }
        const int c = top.second++;
        const int32_t t = b + c;
        if (t <= 0 || t >= un) continue;
        if (u[t].check != top.first + 1) continue;
        const char ch = LabelChar(c);
        if (ch == 0) continue;
        cur.push_back(ch);
        ++*visited;
        emit_terms(t);
        stack.push_back(std::make_pair(t, 1));
    }
}

/* ------------------------------------------------------------------ */
/* 持久化：快照 + WAL                                                    */
/* ------------------------------------------------------------------ */

bool UserTrie::LoadSnapshot() {
    if (dat_path_.empty()) return false;
    ime::MappedFile map;
    if (!map.Open(dat_path_.c_str())) return false;
    const void* base = map.data();
    const size_t size = map.size();

    const uint32_t* hdr = (const uint32_t*)base;
    if (size < 16 || hdr[0] != kDatMagic) return false;
    uint32_t version = hdr[1];
    size_t hdr_size = 0;
    if (version == kDatVersionOld) {
        hdr_size = 16;
        log_consumed_ = 0;
    } else if (version == kDatVersion) {
        hdr_size = 20;
        if (size < 20) return false;
        log_consumed_ = hdr[4];
    } else {
        return false;
    }

    uint32_t cap = hdr[2];
    uint32_t used = hdr[3];
    if (cap < 64 || cap > kMaxSlots || used > cap) return false;
    size_t off = hdr_size;
    if (size < off + (size_t)cap * sizeof(DatUnit)) return false;
    const DatUnit* su = (const DatUnit*)((const char*)base + off);
    off += (size_t)cap * sizeof(DatUnit);

    if (size < off + 4) return false;
    uint32_t nw = 0;
    std::memcpy(&nw, (const char*)base + off, 4);
    off += 4;
    if (nw > (1u << 26)) return false;
    if (size < off + (size_t)nw * sizeof(Entry) + 4) return false;
    const Entry* sw = (const Entry*)((const char*)base + off);
    off += (size_t)nw * sizeof(Entry);

    uint32_t ps = 0;
    std::memcpy(&ps, (const char*)base + off, 4);
    off += 4;
    if (ps > (64u << 20)) return false;
    if (size < off + ps) return false;
    const char* sp = (const char*)base + off;

    /* 校验全部通过：把映射所有权从局部 map 交给快照成员 */
    snap_map_ = (void*)map.Release();
    snap_map_size_ = size;
    snap_u_ = su; snap_u_n_ = (int32_t)cap;
    snap_w_ = sw; snap_w_n_ = (int32_t)nw;
    snap_pool_ = sp; snap_pool_n_ = ps;
    snap_ = true;
    used_ = (int32_t)used;

    /* 快照里的 base 都是最终值，游标续到最大值之后即可 */
    cursor_ = 1;
    for (int32_t i = 0; i < (int32_t)cap; ++i) {
        if (su[i].base > cursor_) cursor_ = su[i].base;
    }
    return true;
}

bool UserTrie::Materialize() {
    if (!snap_) return true;
    try {
        u_.assign(snap_u_, snap_u_ + snap_u_n_);
        words_.assign(snap_w_, snap_w_ + snap_w_n_);
        pool_.clear();
        if (snap_pool_n_ > 0) pool_.assign(snap_pool_, snap_pool_n_);
    } catch (...) {
        return false;
    }
    /* 旧库条目 pad=0（没记过上次使用日）：补成"今天"，之后正常按它衰减。
       只读不写的旧快照不必整理——查询侧把 last_day==0 当"今天"处理（age=0）。
       幂等：Save 落盘后条目都有真实 pad，再 Materialize 无 pad==0 可补。 */
    uint16_t today = TodayDay();
    for (Entry& e : words_) {
        if (e.pad == 0) e.pad = today;
    }
    UnmapSnapshot();
    return true;
}

int UserTrie::ReplayLog() {
    if (log_path_.empty()) return 0;
    std::ifstream f(log_path_, std::ios::binary);
    if (!f) return 0;

    /* 跳过快照已经包含的部分，只重放增量 */
    if (log_consumed_ > 0) {
        f.seekg(0, std::ios::end);
        std::streamoff total = f.tellg();
        f.seekg(std::min<std::streamoff>((std::streamoff)log_consumed_,
                                          total < 0 ? 0 : total));
    }

    replaying_ = true;
    int n = 0;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        size_t p1 = line.find('\t');
        if (p1 == std::string::npos) continue;
        size_t p2 = line.find('\t', p1 + 1);
        if (p2 == std::string::npos) continue;

        std::string py = line.substr(0, p1);
        std::string wd = line.substr(p1 + 1, p2 - p1 - 1);
        float d = (float)std::atof(line.c_str() + p2 + 1);
        /* 负数=降级（同键下用户改选了别的词），必须重放，否则重开后旧词又回来 */
        if (wd.empty() || d == 0.0f) continue;
        if (!IsCjkWord(wd)) continue;   /* 丢掉历史脏数据 */
        /* 第 4 列 = 事件日（新格式）。旧版 3 列行没有日期 → day=0，
           重放不重置已有条目的 last_day（见 AddDay 注释）。 */
        uint16_t day = 0;
        const size_t p3 = line.find('\t', p2 + 1);
        if (p3 != std::string::npos) {
            const long v = std::atol(line.c_str() + p3 + 1);
            if (v > 0) day = (uint16_t)v;
        }
        AddDay(py, wd, d, day);
        ++n;
    }
    replaying_ = false;
    return n;
}

bool UserTrie::Save() {
    if (dat_path_.empty()) return false;

    std::string tmp = dat_path_ + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;

    /* 快照写完后紧接着截断 WAL，因此表头里的"已消费字节数"恒为 0；
       字段保留是为了兼容后续可能的增量方案。 */
    uint32_t hdr[5] = {kDatMagic, kDatVersion, (uint32_t)USize(),
                       (uint32_t)used_, 0};
    bool ok = std::fwrite(hdr, sizeof(uint32_t), 5, f) == 5;
    ok = ok && std::fwrite(U(), sizeof(DatUnit), (size_t)USize(), f) == (size_t)USize();

    uint32_t nw = (uint32_t)WSize();
    ok = ok && std::fwrite(&nw, sizeof(uint32_t), 1, f) == 1;
    if (ok && nw) {
        ok = std::fwrite(W(), sizeof(Entry), nw, f) == nw;
    }
    uint32_t ps = (uint32_t)PoolSize();
    ok = ok && std::fwrite(&ps, sizeof(uint32_t), 1, f) == 1;
    if (ok && ps) {
        ok = std::fwrite(Pool(), 1, ps, f) == ps;
    }
    ok = ok && std::fflush(f) == 0;
#ifdef _WIN32
    if (ok) ok = _commit(_fileno(f)) == 0;
#else
    if (ok) ok = ::fsync(fileno(f)) == 0;
#endif
    std::fclose(f);

    if (!ok) {
        std::remove(tmp.c_str());
        return false;
    }

#ifdef _WIN32
    if (!MoveFileExA(tmp.c_str(), dat_path_.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::remove(tmp.c_str());
        return false;
    }
#else
    if (std::rename(tmp.c_str(), dat_path_.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
#endif

    /* 快照落盘成功后才清空 WAL：顺序颠倒会丢数据 */
    if (log_out_.is_open()) log_out_.close();
    if (!log_path_.empty()) {
        FILE* lf = std::fopen(log_path_.c_str(), "wb");
        if (lf) std::fclose(lf);
        log_out_.open(log_path_, std::ios::app | std::ios::binary);
    }
    log_consumed_ = 0;
    pending_ = 0;
    return true;
}

/* ------------------------------------------------------------------ */
/* 打开                                                                */
/* ------------------------------------------------------------------ */

bool UserTrie::Open(const std::string& dat_path, const std::string& log_path,
                    const UserTrieOptions& opt) {
    opt_ = opt;
    dat_path_ = dat_path;
    log_path_ = log_path;
    Reset();
    LoadSnapshot();          /* 失败不影响，日志仍可重放 */
    int replayed = ReplayLog();
    if (replayed > 0) {
        /* 老安装/迁移场景日志可能很长：一次整理掉，别让它每次启动都重放 */
        if (opt_.compact_threshold > 0 && replayed >= opt_.compact_threshold) {
            if (!Save()) pending_ = replayed;
        } else {
            pending_ = replayed;
        }
    }
    if (!log_path_.empty()) {
        /* 重入安全：ime_user_wipe 会在同一对象上二次 Open，
           先关掉旧日志流，否则 open() 静默失败、新写入落到已删文件 */
        if (log_out_.is_open()) log_out_.close();
        log_out_.open(log_path_, std::ios::app | std::ios::binary);
    }
    return true;
}

}  // namespace ime

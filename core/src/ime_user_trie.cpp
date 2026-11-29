#include "ime_user_trie.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#ifdef _WIN32
#  include <io.h>
#  include <windows.h>
#else
#  include <unistd.h>
#endif

namespace ime {
namespace {

const uint32_t kDatMagic = 0x54414455u;  /* 'UDAT' */
const uint32_t kDatVersion = 1;
const int      kAlphabet = 26;           /* 拼音只含 a-z */
const size_t   kMaxSlots = (size_t)1 << 26;

inline int Label(char ch) {
    /* a-z → 1..26，其余字符由调用方过滤 */
    unsigned char c = (unsigned char)ch;
    if (c < 'a' || c > 'z') return 0;
    return (int)(c - 'a') + 1;
}

/* 只保留 a-z，与 Traverse 的过滤规则保持一致 */
std::string CleanKey(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c >= 'a' && c <= 'z') out.push_back(c);
    }
    return out;
}

}  // namespace

/* ------------------------------------------------------------------ */
/* 构造 / 释放                                                          */
/* ------------------------------------------------------------------ */

UserTrie::UserTrie() { Reset(); }

UserTrie::~UserTrie() = default;

void UserTrie::Reset() {
    int cap = opt_.initial_capacity > 0 ? opt_.initial_capacity : 4096;
    if (cap < 64) cap = 64;
    u_.assign((size_t)cap, DatUnit{0, 0, -1});
    u_[0] = DatUnit{0, -1, -1};   /* 根：check = -1 */
    used_ = 0;
    cursor_ = 1;
    words_.clear();
    pool_.clear();
    pending_ = 0;
}

size_t UserTrie::MemoryBytes() const {
    return u_.capacity() * sizeof(DatUnit) + words_.capacity() * sizeof(Entry) +
           pool_.capacity() + sizeof(*this);
}

std::string UserTrie::WordOf(const Entry& e) const {
    if (e.off + (size_t)e.len > pool_.size()) return std::string();
    return std::string(pool_.data() + e.off, e.len);
}

/* ------------------------------------------------------------------ */
/* 结构层：转移 / 定位                                                   */
/* ------------------------------------------------------------------ */

int32_t UserTrie::Child(int32_t s, int c) const {
    if (s < 0 || s >= (int32_t)u_.size()) return -1;
    int32_t b = u_[s].base;
    if (b <= 0) return -1;
    int32_t t = b + c;   /* c 已由调用方保证落在 1..26 */
    if (t <= 0 || t >= (int32_t)u_.size()) return -1;
    if (u_[t].check != s + 1) return -1;
    return t;
}

int32_t UserTrie::Find(const std::string& key) const {
    int32_t s = 0;
    for (char ch : key) {
        int c = Label(ch);
        if (c == 0) continue;
        s = Child(s, c);
        if (s < 0) return -1;
    }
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
 * 先摘除全部子节点（check 清零），再找新 base，最后重放。失败回滚。 */
bool UserTrie::Relocate(int32_t s, int32_t must_free) {
    int32_t ob = u_[s].base;
    if (ob <= 0) return true;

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
    if (items.empty()) { u_[s].base = 0; return true; }

    int32_t nb = FindBaseFor(s, labels, must_free);
    if (nb < 0) return false;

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
    int32_t s = 0;
    for (size_t i = 0; i < len; ++i) {
        int c = Label(key[i]);
        if (c == 0) continue;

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
            if (u_[t].check != 0) {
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
    return s;
}

/* ------------------------------------------------------------------ */
/* 写入                                                                */
/* ------------------------------------------------------------------ */

void UserTrie::Add(const std::string& pinyin, const std::string& word,
                   float delta) {
    if (pinyin.empty() || word.empty() || delta <= 0.0f) return;

    int32_t s = Traverse(pinyin.data(), pinyin.size(), true);
    if (s < 0) return;

    for (int32_t e = u_[s].term; e >= 0 && e < (int32_t)words_.size();
         e = (int32_t)words_[e].next) {
        const Entry& old = words_[e];
        if (old.len == word.size() && old.off + word.size() <= pool_.size() &&
            std::memcmp(pool_.data() + old.off, word.data(), word.size()) == 0) {
            words_[e].count += delta;
            return;
        }
    }

    Entry ne;
    ne.next = (u_[s].term >= 0) ? (uint32_t)u_[s].term : kNoNext;
    ne.off = (uint32_t)pool_.size();
    ne.len = (uint16_t)word.size();
    ne.pad = 0;
    ne.count = delta;
    pool_.append(word.data(), word.size());
    words_.push_back(ne);
    u_[s].term = (int32_t)words_.size() - 1;

    if (!replaying_) {
        if (log_out_.is_open()) {
            log_out_ << pinyin << '\t' << word << '\t' << delta << '\n';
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
    if (s < 0 || u_[s].term < 0) return;
    std::string key = CleanKey(pinyin);
    for (int32_t e = u_[s].term; e >= 0 && e < (int32_t)words_.size();
         e = (int32_t)words_[e].next) {
        UserHit h;
        h.pinyin = key;
        h.word = WordOf(words_[e]);
        h.count = words_[e].count;
        out.push_back(h);
    }
}

void UserTrie::Prefix(const std::string& pinyin, std::vector<UserHit>& out) const {
    int32_t s = Find(pinyin);
    if (s < 0) return;
    std::string cur = CleanKey(pinyin);
    Dfs(s, cur, out);
}

void UserTrie::Dfs(int32_t s, std::string& cur, std::vector<UserHit>& out) const {
    for (int32_t e = u_[s].term; e >= 0 && e < (int32_t)words_.size();
         e = (int32_t)words_[e].next) {
        UserHit h;
        h.pinyin = cur;
        h.word = WordOf(words_[e]);
        h.count = words_[e].count;
        out.push_back(h);
    }
    int32_t b = u_[s].base;
    if (b <= 0) return;
    for (int c = 1; c <= kAlphabet; ++c) {
        int32_t t = b + c;
        if (t <= 0 || t >= (int32_t)u_.size()) continue;
        if (u_[t].check != s + 1) continue;
        cur.push_back((char)('a' + c - 1));
        Dfs(t, cur, out);
        cur.pop_back();
    }
}

/* ------------------------------------------------------------------ */
/* 持久化：快照 + WAL                                                    */
/* ------------------------------------------------------------------ */

bool UserTrie::Load() {
    if (dat_path_.empty()) return false;
    FILE* f = std::fopen(dat_path_.c_str(), "rb");
    if (!f) return false;   /* 不存在属于正常情况 */

    uint32_t hdr[4] = {0, 0, 0, 0};
    if (std::fread(hdr, sizeof(uint32_t), 4, f) != 4 ||
        hdr[0] != kDatMagic || hdr[2] < 64 || hdr[2] > kMaxSlots) {
        std::fclose(f);
        return false;       /* 损坏则当作空词库，日志可重建 */
    }

    u_.assign((size_t)hdr[2], DatUnit{0, 0, -1});
    if (std::fread(u_.data(), sizeof(DatUnit), hdr[2], f) != hdr[2]) {
        std::fclose(f);
        Reset();
        return false;
    }
    u_[0].check = -1;
    used_ = (int32_t)hdr[3];

    uint32_t nw = 0;
    if (std::fread(&nw, sizeof(uint32_t), 1, f) != 1 || nw > (1u << 26)) {
        std::fclose(f);
        Reset();
        return false;
    }
    words_.resize(nw);
    if (nw && std::fread(words_.data(), sizeof(Entry), nw, f) != nw) {
        std::fclose(f);
        Reset();
        return false;
    }

    uint32_t ps = 0;
    if (std::fread(&ps, sizeof(uint32_t), 1, f) != 1 || ps > (64u << 20)) {
        std::fclose(f);
        Reset();
        return false;
    }
    pool_.resize(ps);
    if (ps && std::fread(&pool_[0], 1, ps, f) != ps) {
        std::fclose(f);
        Reset();
        return false;
    }

    std::fclose(f);

    /* 快照里的 base 都是最终值，游标续到最大值之后即可 */
    cursor_ = 1;
    for (const auto& u : u_) {
        if (u.base > cursor_) cursor_ = u.base;
    }
    return true;
}

int UserTrie::ReplayLog() {
    if (log_path_.empty()) return 0;
    std::ifstream f(log_path_);
    if (!f) return 0;

    replaying_ = true;
    int n = 0;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        size_t p1 = line.find('\t');
        if (p1 == std::string::npos) continue;
        size_t p2 = line.find('\t', p1 + 1);
        if (p2 == std::string::npos) continue;

        std::string py = line.substr(0, p1);
        std::string wd = line.substr(p1 + 1, p2 - p1 - 1);
        float d = (float)std::atof(line.c_str() + p2 + 1);
        if (wd.empty() || d <= 0.0f) continue;
        Add(py, wd, d);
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

    uint32_t hdr[4] = {kDatMagic, kDatVersion, (uint32_t)u_.size(),
                       (uint32_t)used_};
    bool ok = std::fwrite(hdr, sizeof(uint32_t), 4, f) == 4;
    ok = ok && std::fwrite(u_.data(), sizeof(DatUnit), u_.size(), f) == u_.size();

    uint32_t nw = (uint32_t)words_.size();
    ok = ok && std::fwrite(&nw, sizeof(uint32_t), 1, f) == 1;
    if (ok && nw) {
        ok = std::fwrite(words_.data(), sizeof(Entry), nw, f) == nw;
    }
    uint32_t ps = (uint32_t)pool_.size();
    ok = ok && std::fwrite(&ps, sizeof(uint32_t), 1, f) == 1;
    if (ok && ps) {
        ok = std::fwrite(pool_.data(), 1, ps, f) == ps;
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
    Load();          /* 失败不影响，日志仍可重放 */
    ReplayLog();
    if (!log_path_.empty()) {
        log_out_.open(log_path_, std::ios::app | std::ios::binary);
    }
    return true;
}

}  // namespace ime

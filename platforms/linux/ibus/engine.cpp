/*
 * dapeng-ibus —— 大鹏拼音的 IBus 引擎
 *
 * 作为独立引擎进程由 ibus-daemon 拉起，通过 IBus D-Bus 协议与客户端
 * （GTK/Qt/Chromium/Electron）交互；拼音查询与学习全部复用 core。
 */

#include <ibus.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "ime_core.h"

namespace {

constexpr int kPageSize = 9;
constexpr int kMaxCandidates = 64;

ImeEngine *g_engine = nullptr;

/* ------------------------------------------------------------------ */
/* 词库路径                                                            */
/* ------------------------------------------------------------------ */

std::string dirnameOf(const std::string &path) {
    const size_t pos = path.find_last_of('/');
    return pos == std::string::npos ? std::string(".") : path.substr(0, pos);
}

bool fileReadable(const std::string &path) {
    return access(path.c_str(), R_OK) == 0;
}

std::string executablePath() {
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) {
        return {};
    }
    buf[n] = '\0';
    return buf;
}

std::string resolveDataDir() {
    std::vector<std::string> candidates;
    if (const char *env = std::getenv("DAPENGIME_DATADIR"); env && *env) {
        candidates.emplace_back(env);
    }
    const std::string exe = executablePath();
    if (!exe.empty()) {
        const std::string dir = dirnameOf(exe);
        candidates.emplace_back(dir + "/data");
        candidates.emplace_back(dir + "/../../../../data");
        candidates.emplace_back(dir + "/../../../data");
        candidates.emplace_back(dir + "/../../data");
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        candidates.emplace_back(std::string(home) + "/.local/share/dapengime");
    }
    candidates.emplace_back("/usr/share/dapengime");

    for (const auto &dir : candidates) {
        if (fileReadable(dir + "/base.fst")) {
            char resolved[4096];
            if (realpath(dir.c_str(), resolved)) {
                return resolved;
            }
            return dir;
        }
    }
    return {};
}

std::string resolveUserDict() {
    if (const char *env = std::getenv("DAPENGIME_USERDICT"); env && *env) {
        return env;
    }
    const char *home = std::getenv("HOME");
    if (!home || !*home) {
        return {};
    }
    const std::string dir = std::string(home) + "/.local/share/dapengime";
    mkdir(dir.c_str(), 0755);
    return dir + "/user-ibus.txt";
}

}  // namespace

/* ------------------------------------------------------------------ */
/* 引擎状态                                                            */
/* ------------------------------------------------------------------ */

typedef struct _DapengEngine {
    IBusEngine parent;
    struct EngineState *state;
} DapengEngine;

typedef struct _DapengEngineClass {
    IBusEngineClass parent;
} DapengEngineClass;

struct EngineState {
    std::string buffer;
    int cursor = 0;        /* 光标在 buffer 中的位置：退格删前、字母插光标处 */
    std::vector<ImeCandidate> cands;
    int page = 0;
    bool emoji = false;   /* ":" 触发的表情检索模式 */
    /* 声母整句：本次命中的输入与置顶候选，上屏时据此选专用学词接口 */
    std::string abbrev_input;
    std::vector<std::string> abbrev_words;
    /* 自动成词的累积链：逐字选「董」+「思」+「佟」才能记住三字整词 */
    std::string learnChainWord;
    std::string learnChainPinyin;
};

G_DEFINE_TYPE(DapengEngine, dapeng_engine, IBUS_TYPE_ENGINE)

namespace {

void hideAll(IBusEngine *engine) {
    ibus_engine_hide_preedit_text(engine);
    ibus_engine_hide_lookup_table(engine);
}

void clearLearnChain(EngineState *st) {
    st->learnChainWord.clear();
    st->learnChainPinyin.clear();
}

/* UTF-8 字符数：只数首字节，用于自动成词的 2~4 字上限 */
int utf8Count(const std::string &s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

void commitText(IBusEngine *engine, const std::string &text) {
    if (text.empty()) {
        return;
    }
    ibus_engine_commit_text(engine, ibus_text_new_from_string(text.c_str()));
}

void refresh(DapengEngine *self) {
    IBusEngine *engine = IBUS_ENGINE(self);
    EngineState *st = self->state;

    if (st->buffer.empty()) {
        st->cursor = 0;
        st->cands.clear();
        st->page = 0;
        hideAll(engine);
        return;
    }

    if (st->cursor < 0) st->cursor = 0;
    if (st->cursor > static_cast<int>(st->buffer.size())) {
        st->cursor = static_cast<int>(st->buffer.size());
    }

    st->cands.resize(kMaxCandidates);
    int n;
    if (st->emoji) {
        n = ime_query_emoji(g_engine, st->buffer.c_str(), kMaxCandidates,
                            st->cands.data());
    } else {
        /* 统一入口：声母整句 → 整句 → 整词 → 混拼，顺序写死在 core。
           各平台外壳只调这一个函数，不再各自拼装候选。 */
        n = ime_query_unified(g_engine, st->buffer.c_str(), kMaxCandidates,
                              st->cands.data());
    }
    if (n < 0) {
        n = 0;
    }
    st->cands.resize(static_cast<size_t>(n));

    /* 整串字母被一条候选吃完的，学词时走整句学习（记词级 bigram） */
    st->abbrev_input.clear();
    st->abbrev_words.clear();
    if (!st->emoji && st->buffer.size() >= 2 && st->buffer.size() <= 24) {
        bool letters = true;
        for (char c : st->buffer) {
            if (c < 'a' || c > 'z') {
                letters = false;
                break;
            }
        }
        if (letters) {
            for (const auto &c : st->cands) {
                if (c.pinyin_len == static_cast<int>(st->buffer.size())) {
                    st->abbrev_words.push_back(c.word);
                }
            }
            if (!st->abbrev_words.empty()) {
                st->abbrev_input = st->buffer;
            }
        }
    }

    if (std::getenv("DAPENGIME_DEBUG")) {
        if (FILE *f = std::fopen("/tmp/dapeng-debug.log", "a")) {
            std::fprintf(f, "buf=%s n=%d:", st->buffer.c_str(), n);
            for (int i = 0; i < n && i < 8; ++i) {
                std::fprintf(f, " %s(%.1f)", st->cands[i].word, st->cands[i].weight);
            }
            std::fprintf(f, "\n");
            std::fclose(f);
        }
    }

    const int pages = std::max(1, (n + kPageSize - 1) / kPageSize);
    if (st->page >= pages) {
        st->page = pages - 1;
    }
    if (st->page < 0) {
        st->page = 0;
    }

    const std::string preedit = st->emoji ? "：" + st->buffer : st->buffer;
    /* 预编辑栏光标：表情模式恒在末尾（"：" 占 1 个字符） */
    const guint preedit_cursor =
        st->emoji ? static_cast<guint>(g_utf8_strlen(preedit.c_str(), -1))
                  : static_cast<guint>(st->cursor);
    ibus_engine_update_preedit_text(
        engine, ibus_text_new_from_string(preedit.c_str()), preedit_cursor, TRUE);

    IBusLookupTable *table = ibus_lookup_table_new(kPageSize, 0, TRUE, FALSE);
    for (int i = 0; i < n; ++i) {
        ibus_lookup_table_append_candidate(
            table, ibus_text_new_from_string(st->cands[i].word));
    }
    const guint cursor =
        n > 0 ? static_cast<guint>(std::min(st->page * kPageSize, n - 1)) : 0;
    ibus_lookup_table_set_cursor_pos(table, cursor);
    ibus_engine_update_lookup_table(engine, table, n > 0);
}

void commitCandidate(DapengEngine *self, int index) {
    IBusEngine *engine = IBUS_ENGINE(self);
    EngineState *st = self->state;
    if (index < 0 || index >= static_cast<int>(st->cands.size())) {
        return;
    }

    const ImeCandidate cand = st->cands[index];
    const bool emoji_mode = st->emoji;
    /* pinyin_len 为负 = 这段拼音不是这个词的完整拼音（词典前缀扩展、拼错纠正、
       模糊命中），上屏照样按绝对值吃掉字母，但不学词——否则 kaifa 选「开放」
       会写成 kaifa → 开放。 */
    int consume = cand.pinyin_len;
    const bool learnable = consume >= 0;
    if (consume < 0) consume = -consume;
    if (consume <= 0) consume = static_cast<int>(st->buffer.size());
    consume = std::min(consume, static_cast<int>(st->buffer.size()));

    const std::string py = st->buffer.substr(0, static_cast<size_t>(consume));
    const std::string word(cand.word);
    bool abbrev_hit = false;
    if (learnable && !emoji_mode) {
        /* 声母整句候选：走专用学词接口，按解出的词序列记 bigram，
           并把整句以声母串为键写进用户词库 */
        if (!st->abbrev_input.empty() && st->abbrev_input == st->buffer) {
            for (const auto &w : st->abbrev_words) {
                if (w == cand.word) {
                    ime_learn_abbrev_sentence(g_engine, py.c_str(),
                                              cand.word, 1.0f);
                    abbrev_hit = true;
                    break;
                }
            }
        }
        if (!abbrev_hit) {
            ime_learn(g_engine, py.c_str(), cand.word, 1.0f);
        }
    }

    /* 自动成词（累积式）：逐字选「董」+「思」+「佟」，最后整体记住
       dongsitong→董思佟。旧版没有累积链，三字词永远学不进去。 */
    if (learnable && !emoji_mode && !abbrev_hit) {
        const std::string combo_word = st->learnChainWord + word;
        const std::string combo_py = st->learnChainPinyin + py;
        const int chars = utf8Count(combo_word);
        if (chars == 1) {
            st->learnChainWord = combo_word;
            st->learnChainPinyin = combo_py;
        } else if (chars <= 4 && combo_py.size() <= 32) {
            st->learnChainWord = combo_word;
            st->learnChainPinyin = combo_py;
            ime_learn(g_engine, combo_py.c_str(), combo_word.c_str(), 1.0f);
        } else {
            clearLearnChain(st);
        }
    } else {
        clearLearnChain(st);
    }

    commitText(engine, cand.word);

    st->buffer.erase(0, static_cast<size_t>(consume));
    /* 被吃掉的段在光标前面时，光标跟着往前挪 */
    st->cursor = st->cursor > consume ? st->cursor - consume : 0;
    if (st->cursor > static_cast<int>(st->buffer.size())) {
        st->cursor = static_cast<int>(st->buffer.size());
    }
    st->page = 0;
    if (st->buffer.empty()) {
        st->emoji = false;
        clearLearnChain(st);
        st->cands.clear();
        hideAll(engine);
    } else {
        refresh(self);
    }
}

void commitRaw(DapengEngine *self) {
    IBusEngine *engine = IBUS_ENGINE(self);
    EngineState *st = self->state;
    commitText(engine, st->buffer);
    st->buffer.clear();
    clearLearnChain(st);
    st->cursor = 0;
    st->cands.clear();
    st->page = 0;
    hideAll(engine);
}

/* 表情检索模式下的按键：空格/数字上屏，Esc 退出，其它字符继续检索 */
gboolean handleEmojiKey(DapengEngine *self, guint keyval) {
    IBusEngine *engine = IBUS_ENGINE(self);
    EngineState *st = self->state;

    switch (keyval) {
    case IBUS_KEY_BackSpace:
        if (!st->buffer.empty()) {
            st->buffer.pop_back();
        }
        st->page = 0;
        if (st->buffer.empty()) {
            st->emoji = false;
            st->cands.clear();
            hideAll(engine);
        } else {
            refresh(self);
        }
        return TRUE;
    case IBUS_KEY_Escape:
        st->emoji = false;
        st->buffer.clear();
        clearLearnChain(st);
        st->cands.clear();
        st->page = 0;
        hideAll(engine);
        return TRUE;
    case IBUS_KEY_Return:
    case IBUS_KEY_KP_Enter:
        commitRaw(self);
        st->emoji = false;
        return TRUE;
    case IBUS_KEY_space:
        if (!st->cands.empty()) {
            commitCandidate(self, st->page * kPageSize);
        } else {
            st->emoji = false;
            st->buffer.clear();
            clearLearnChain(st);
            hideAll(engine);
        }
        return TRUE;
    case IBUS_KEY_Page_Up:
    case IBUS_KEY_Left:
        if (st->page > 0) {
            --st->page;
            refresh(self);
        }
        return TRUE;
    case IBUS_KEY_Page_Down:
    case IBUS_KEY_Right: {
        const int pages =
            std::max(1, (static_cast<int>(st->cands.size()) + kPageSize - 1) /
                            kPageSize);
        if (st->page + 1 < pages) {
            ++st->page;
            refresh(self);
        }
        return TRUE;
    }
    default:
        break;
    }

    int digit = 0;
    if (keyval >= IBUS_KEY_1 && keyval <= IBUS_KEY_9) {
        digit = static_cast<int>(keyval - IBUS_KEY_1) + 1;
    } else if (keyval >= IBUS_KEY_KP_1 && keyval <= IBUS_KEY_KP_9) {
        digit = static_cast<int>(keyval - IBUS_KEY_KP_1) + 1;
    }
    if (digit > 0) {
        const int index = st->page * kPageSize + (digit - 1);
        if (index < static_cast<int>(st->cands.size())) {
            commitCandidate(self, index);
        }
        return TRUE;
    }

    guint k = keyval;
    if (k >= 'A' && k <= 'Z') {
        k = k - 'A' + 'a';
    }
    if (k >= 'a' && k <= 'z') {
        st->buffer.push_back(static_cast<char>(k));
        st->page = 0;
        refresh(self);
        return TRUE;
    }

    /* 其它键退出表情模式，按键交给应用 */
    st->emoji = false;
    st->buffer.clear();
    clearLearnChain(st);
    st->cands.clear();
    st->page = 0;
    hideAll(engine);
    return FALSE;
}

gboolean onProcessKey(IBusEngine *engine, guint keyval, guint keycode,
                      guint state) {
    (void)keycode;
    DapengEngine *self = reinterpret_cast<DapengEngine *>(engine);
    EngineState *st = self->state;

    /* 松开事件不参与组词，否则每个字母会被处理两次 */
    if (state & IBUS_RELEASE_MASK) {
        return FALSE;
    }

    if (state & (IBUS_CONTROL_MASK | IBUS_MOD1_MASK | IBUS_SUPER_MASK)) {
        if (!st->buffer.empty()) {
            commitRaw(self);
        }
        st->emoji = false;
        return FALSE;
    }

    /* 文本模式、无待上屏拼音时，输入 : 或 ： 进入表情检索 */
    if (!st->emoji && st->buffer.empty() &&
        (keyval == ':' || keyval == 0xFF1A)) {
        st->emoji = true;
        st->page = 0;
        refresh(self);
        return TRUE;
    }
    if (st->emoji) {
        return handleEmojiKey(self, keyval);
    }

    guint k = keyval;
    if (k >= 'A' && k <= 'Z') {
        k = k - 'A' + 'a';
    }
    if (k >= 'a' && k <= 'z') {
        if (st->cursor < 0) st->cursor = 0;
        if (st->cursor > static_cast<int>(st->buffer.size())) {
            st->cursor = static_cast<int>(st->buffer.size());
        }
        st->buffer.insert(st->buffer.begin() + st->cursor,
                          static_cast<char>(k));
        ++st->cursor;
        st->page = 0;
        refresh(self);
        return TRUE;
    }

    if (st->buffer.empty()) {
        return FALSE;
    }

    switch (keyval) {
    case IBUS_KEY_BackSpace:
        if (st->cursor > 0) {
            st->buffer.erase(st->cursor - 1, 1);
            --st->cursor;
        } else {
            /* 光标已在拼音最前面：不再动后面的字母 */
            return TRUE;
        }
        st->page = 0;
        if (st->buffer.empty()) {
            st->cands.clear();
            hideAll(engine);
        } else {
            refresh(self);
        }
        return TRUE;
    case IBUS_KEY_space:
        if (!st->cands.empty()) {
            commitCandidate(self, st->page * kPageSize);
        } else {
            commitRaw(self);
        }
        return TRUE;
    case IBUS_KEY_Return:
    case IBUS_KEY_KP_Enter:
        commitRaw(self);
        return TRUE;
    case IBUS_KEY_Escape:
        st->buffer.clear();
        st->cursor = 0;
        st->cands.clear();
        st->page = 0;
        hideAll(engine);
        return TRUE;
    case IBUS_KEY_Page_Up:
        if (st->page > 0) {
            --st->page;
            refresh(self);
        }
        return TRUE;
    case IBUS_KEY_Page_Down: {
        const int pages =
            std::max(1, (static_cast<int>(st->cands.size()) + kPageSize - 1) /
                            kPageSize);
        if (st->page + 1 < pages) {
            ++st->page;
            refresh(self);
        }
        return TRUE;
    }
    /* ←/→ 在拼音里挪光标（和主流 IME 一致），翻页交给 PageUp/PageDown */
    case IBUS_KEY_Left:
        if (st->cursor > 0) {
            --st->cursor;
            refresh(self);
        }
        return TRUE;
    case IBUS_KEY_Right:
        if (st->cursor < static_cast<int>(st->buffer.size())) {
            ++st->cursor;
            refresh(self);
        }
        return TRUE;
    default:
        break;
    }

    int digit = 0;
    if (keyval >= IBUS_KEY_1 && keyval <= IBUS_KEY_9) {
        digit = static_cast<int>(keyval - IBUS_KEY_1) + 1;
    } else if (keyval >= IBUS_KEY_KP_1 && keyval <= IBUS_KEY_KP_9) {
        digit = static_cast<int>(keyval - IBUS_KEY_KP_1) + 1;
    }
    if (digit > 0) {
        const int index = st->page * kPageSize + (digit - 1);
        if (index < static_cast<int>(st->cands.size())) {
            commitCandidate(self, index);
        }
        return TRUE;
    }

    /* 其它按键：先把拼音原样上屏，再把按键交给应用 */
    commitRaw(self);
    return FALSE;
}

void onCandidateClicked(IBusEngine *engine, guint index, guint button,
                        guint state) {
    (void)button;
    (void)state;
    commitCandidate(reinterpret_cast<DapengEngine *>(engine), static_cast<int>(index));
}

void onFocusOut(IBusEngine *engine) {
    DapengEngine *self = reinterpret_cast<DapengEngine *>(engine);
    if (!self->state->buffer.empty()) {
        commitRaw(self);
    }
    self->state->emoji = false;
    /* 换应用就断上下文，避免把别的窗口的上屏词带进 bigram 组句 */
    ime_break_context(g_engine);
    hideAll(engine);
}

void onReset(IBusEngine *engine) {
    DapengEngine *self = reinterpret_cast<DapengEngine *>(engine);
    self->state->buffer.clear();
    clearLearnChain(self->state);
    self->state->cursor = 0;
    self->state->cands.clear();
    self->state->page = 0;
    self->state->emoji = false;
    hideAll(engine);
}

}  // namespace

/* G_DEFINE_TYPE 在全局作用域声明了这两个函数，定义也必须放在全局作用域 */
void dapeng_engine_init(DapengEngine *self) {
    self->state = new EngineState();
}

void dapeng_engine_class_init(DapengEngineClass *klass) {
    G_OBJECT_CLASS(klass)->finalize = [](GObject *obj) {
        DapengEngine *self = reinterpret_cast<DapengEngine *>(obj);
        delete self->state;
        self->state = nullptr;
        G_OBJECT_CLASS(dapeng_engine_parent_class)->finalize(obj);
    };

    IBusEngineClass *engine_class = IBUS_ENGINE_CLASS(klass);
    engine_class->process_key_event = onProcessKey;
    engine_class->candidate_clicked = onCandidateClicked;
    engine_class->focus_out = onFocusOut;
    engine_class->reset = onReset;
}

int main(int argc, char **argv) {
    /* ibus-daemon 刷新缓存时会用 `--xml` 询问引擎自带的组件描述 */
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--xml") == 0) {
            std::printf(
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                "<engines>\n"
                "  <engine>\n"
                "    <name>dapeng</name>\n"
                "    <longname>大鹏拼音</longname>\n"
                "    <description>大鹏拼音输入法</description>\n"
                "    <language>zh</language>\n"
                "    <license>BSD-3-Clause</license>\n"
                "    <author>dapengime</author>\n"
                "    <icon>ibus-keyboard</icon>\n"
                "    <layout>us</layout>\n"
                "    <rank>1</rank>\n"
                "  </engine>\n"
                "</engines>\n");
            return 0;
        }
    }

    ibus_init();

    const std::string dataDir = resolveDataDir();
    if (dataDir.empty()) {
        std::fprintf(stderr,
                     "dapeng-ibus: 找不到词库目录（base.fst）。可用 "
                     "DAPENGIME_DATADIR 指定。\n");
        return 1;
    }
    const std::string userDict = resolveUserDict();
    g_engine = ime_open((dataDir + "/base.fst").c_str(),
                        (dataDir + "/keys.bin").c_str(),
                        (dataDir + "/candidates.bin").c_str(),
                        userDict.empty() ? nullptr : userDict.c_str());
    if (!g_engine) {
        std::fprintf(stderr, "dapeng-ibus: 打开词库失败: %s\n",
                     ime_last_error());
        return 1;
    }

    IBusBus *bus = ibus_bus_new();
    if (!ibus_bus_is_connected(bus)) {
        std::fprintf(stderr, "dapeng-ibus: 未连接到 ibus-daemon\n");
        return 1;
    }

    const std::string exec = executablePath();
    IBusComponent *component = ibus_component_new(
        "org.dapeng.IBus", "Dapeng Pinyin", "0.1.0", "BSD-3-Clause", "dapengime",
        "", exec.c_str(), "ibus-dapeng");
    ibus_component_add_engine(
        component,
        ibus_engine_desc_new("dapeng", "大鹏拼音", "大鹏拼音输入法", "zh",
                             "BSD-3-Clause", "dapengime", "ibus-keyboard", "us"));
    ibus_bus_register_component(bus, component);

    IBusFactory *factory =
        ibus_factory_new(ibus_bus_get_connection(bus));
    ibus_factory_add_engine(factory, "dapeng", dapeng_engine_get_type());

    ibus_bus_request_name(bus, "org.dapeng.IBus", 0);

    ibus_main();

    if (g_engine) {
        ime_close(g_engine);
        g_engine = nullptr;
    }
    return 0;
}

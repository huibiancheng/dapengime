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

#include "ime_config.h"
#include "ime_core.h"
#include "ime_session.h"

/* 版本号由 build.sh 从仓库根 VERSION 传入，避免各端各写一份 */
#ifndef DAPENGIME_VERSION
#  define DAPENGIME_VERSION "0.0.0-dev"
#endif

namespace {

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
    /* 输入法逻辑全在 core 会话；下面字段只做显示镜像 */
    ImeSession *session = nullptr;
    ImeConfig cfg = {};
    int pageSize = IME_PAGE_SIZE_DEFAULT;

    EngineState() { reloadConfig(); }
    ~EngineState() {
        if (session) { ime_session_close(session); session = nullptr; }
    }

    /* 读设置页写出的 config.json；每页候选数越界一律回落默认 */
    void reloadConfig() {
        ImeConfig loaded;
        char path[4096];
        if (ime_config_path(path, static_cast<int>(sizeof path)) > 0) {
            ime_config_load(path, &loaded);
        } else {
            ime_config_default(&loaded);
        }
        if (loaded.candidates_per_page < IME_PAGE_SIZE_MIN ||
            loaded.candidates_per_page > IME_PAGE_SIZE_MAX) {
            loaded.candidates_per_page = IME_PAGE_SIZE_DEFAULT;
        }
        cfg = loaded;
        pageSize = cfg.candidates_per_page;

        /* 设置页「清空用户词库」：设置页删词库文件并写 .clear-user 标记，
           引擎在这里真正清内存（ime_user_wipe）并删标记。reloadConfig 在
           焦点切回窗口时也会调，所以"清空后切回打字窗口即生效"。 */
        char cfg_path[4096];
        if (ime_config_path(cfg_path, static_cast<int>(sizeof cfg_path)) > 0) {
            std::string dir(cfg_path);
            const size_t sep = dir.find_last_of('/');
            if (sep != std::string::npos) {
                const std::string marker = dir.substr(0, sep + 1) + ".clear-user";
                if (fileReadable(marker)) {
                    ime_user_wipe(g_engine);
                    std::remove(marker.c_str());
                }
            }
        }
    }

    std::string buffer;
    /* 本次 composition 里已经真正上屏（commit 给客户端）的字节数。
       core 的 text 是「已选词 + 剩余拼音」，IBus 这边逐次上屏，
       结尾再 commit 整串时必须减掉这段，否则 abc 打成 ababc。 */
    size_t committed_bytes = 0;
    int cursor = 0;        /* 光标在 buffer 中的位置：退格删前、字母插光标处 */
    std::vector<ImeCandidate> cands;
    int page = 0;
    bool emoji = false;   /* ":" 触发的表情检索模式 */
};

G_DEFINE_TYPE(DapengEngine, dapeng_engine, IBUS_TYPE_ENGINE)

namespace {

void hideAll(IBusEngine *engine) {
    ibus_engine_hide_preedit_text(engine);
    ibus_engine_hide_lookup_table(engine);
}

ImeSession *EnsureSession(EngineState *st) {
    if (st && !st->session && g_engine != nullptr) {
        st->session = ime_session_create(g_engine);
    }
    return st ? st->session : nullptr;
}

void SyncFromCore(EngineState *st) {
    if (!st || !st->session) return;
    st->buffer = ime_session_pinyin(st->session);
    st->cursor = ime_session_cursor(st->session);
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
    ImeSession *s = EnsureSession(st);
    if (s) {
        ime_session_set_mode(s, st->emoji ? IME_SESSION_EMOJI : IME_SESSION_NORMAL);
        ime_session_set_cursor(s, st->cursor);
    }
    const int n = s ? ime_session_query(s, st->cands.data(), kMaxCandidates) : 0;
    if (n < 0) {
        st->cands.clear();
    } else {
        st->cands.resize(static_cast<size_t>(n));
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

    const int pages = std::max(1, (n + st->pageSize - 1) / st->pageSize);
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

    IBusLookupTable *table = ibus_lookup_table_new(st->pageSize, 0, TRUE, FALSE);
    /* 候选栏固定横排：Linux 端不自己画候选窗，方向完全交给面板，
       而面板默认跟系统设置走（Cinnamon 上是竖排），这里钉死横排。 */
    ibus_lookup_table_set_orientation(table, IBUS_ORIENTATION_HORIZONTAL);
    for (int i = 0; i < n; ++i) {
        ibus_lookup_table_append_candidate(
            table, ibus_text_new_from_string(st->cands[i].word));
    }
    const guint cursor =
        n > 0 ? static_cast<guint>(std::min(st->page * st->pageSize, n - 1)) : 0;
    ibus_lookup_table_set_cursor_pos(table, cursor);
    ibus_engine_update_lookup_table(engine, table, n > 0);
}

void commitCandidate(DapengEngine *self, int index) {
    IBusEngine *engine = IBUS_ENGINE(self);
    EngineState *st = self->state;
    if (index < 0 || index >= static_cast<int>(st->cands.size())) {
        return;
    }

    ImeSession *s = EnsureSession(st);
    if (!s) return;
    const std::string word = st->cands[(size_t)index].word;
    ime_session_set_cursor(s, st->cursor);

    /* 学词判定、成词链、缓冲推进全在 core；外壳只写上屏文本 */
    ImeSessionResult r;
    if (!ime_session_select(s, index, &r)) return;
    SyncFromCore(st);
    st->page = 0;

    if (r.kind == IME_SEL_COMMITTED) {
        /* 只补上还没上屏的部分，已选词前面已经 commit 过了 */
        std::string text = r.text;
        if (st->committed_bytes <= text.size()) {
            text = text.substr(st->committed_bytes);
        }
        st->committed_bytes = 0;
        commitText(engine, text);
        st->emoji = false;
        st->cands.clear();
        hideAll(engine);
    } else {
        commitText(engine, word);
        st->committed_bytes += word.size();
        refresh(self);
    }
    return;
}

void commitRaw(DapengEngine *self) {
    IBusEngine *engine = IBUS_ENGINE(self);
    EngineState *st = self->state;
    ImeSession *s = EnsureSession(st);
    ImeSessionResult r;
    if (s && ime_session_commit_raw(s, &r)) {
        std::string text = r.text;
        if (st->committed_bytes <= text.size()) {
            text = text.substr(st->committed_bytes);
        }
        st->committed_bytes = 0;
        commitText(engine, text);
        SyncFromCore(st);
    } else {
        commitText(engine, st->buffer);
        st->buffer.clear();
        st->cursor = 0;
        st->committed_bytes = 0;
    }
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
        if (ImeSession *s = EnsureSession(st)) {
            ImeBackspaceResult b;
            (void)ime_session_backspace(s, &b);
            SyncFromCore(st);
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
        st->committed_bytes = 0;
        if (st->session) ime_session_reset(st->session);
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
            commitCandidate(self, st->page * st->pageSize);
        } else {
            st->emoji = false;
            st->buffer.clear();
            if (st->session) ime_session_reset(st->session);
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
            std::max(1, (static_cast<int>(st->cands.size()) + st->pageSize - 1) /
                            st->pageSize);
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
    if (digit > 0 && digit <= st->pageSize) {
        const int index = st->page * st->pageSize + (digit - 1);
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
    st->committed_bytes = 0;
    if (st->session) ime_session_reset(st->session);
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
        if (ImeSession *s = EnsureSession(st)) {
            ime_session_set_cursor(s, st->cursor);
            ime_session_insert(s, std::string(1, static_cast<char>(k)).c_str());
            SyncFromCore(st);
        }
        st->page = 0;
        refresh(self);
        return TRUE;
    }

    if (st->buffer.empty()) {
        return FALSE;
    }

    /* 翻页键：PageUp/PageDown 始终可用，另外认配置里的键（默认 - / =）。
       命中就吞掉按键，哪怕已经在第一页/最后一页，避免 - 正好上屏。 */
    if (!st->cands.empty()) {
        const char *name = ibus_keyval_name(keyval);
        const int pages = std::max(
            1, (static_cast<int>(st->cands.size()) + st->pageSize - 1) / st->pageSize);
        if (name && ime_config_has_key(st->cfg.page_prev_keys, name)) {
            if (st->page > 0) {
                --st->page;
                refresh(self);
            }
            return TRUE;
        }
        if (name && ime_config_has_key(st->cfg.page_next_keys, name)) {
            if (st->page + 1 < pages) {
                ++st->page;
                refresh(self);
            }
            return TRUE;
        }
    }

    switch (keyval) {
    case IBUS_KEY_BackSpace: {
        ImeSession *s = EnsureSession(st);
        if (!s) return TRUE;
        ime_session_set_cursor(s, st->cursor);
        ImeBackspaceResult b;
        (void)ime_session_backspace(s, &b);
        SyncFromCore(st);
        st->page = 0;
        if (st->buffer.empty()) {
            st->cands.clear();
            hideAll(engine);
        } else {
            refresh(self);
        }
        return TRUE;
    }
    case IBUS_KEY_space:
        if (!st->cands.empty()) {
            commitCandidate(self, st->page * st->pageSize);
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
        st->committed_bytes = 0;
        /* 半路放弃时 core 还留着已选词，不 reset 会漏进下一次输入 */
        if (st->session) ime_session_reset(st->session);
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
            std::max(1, (static_cast<int>(st->cands.size()) + st->pageSize - 1) /
                            st->pageSize);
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
    if (digit > 0 && digit <= st->pageSize) {
        const int index = st->page * st->pageSize + (digit - 1);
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

void onFocusIn(IBusEngine *engine) {
    /* 设置页改完配置、切回窗口就生效，不用重启 ibus-daemon */
    reinterpret_cast<DapengEngine *>(engine)->state->reloadConfig();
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
    if (self->state->session) ime_session_reset(self->state->session);
    self->state->cursor = 0;
    self->state->committed_bytes = 0;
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
    engine_class->focus_in = onFocusIn;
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
        "org.dapeng.IBus", "Dapeng Pinyin", DAPENGIME_VERSION, "BSD-3-Clause",
        "dapengime",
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

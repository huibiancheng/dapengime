/*
 * dapeng-xim —— 独立 XIM 输入法服务器
 *
 * 直接实现 XIM 协议（xcb-imdkit），不依赖 fcitx/ibus。
 * 复用 core 的 C 接口做拼音查询/学习，候选窗由自己用 Xlib + Xft 绘制。
 */

#include <xcb-imdkit/encoding.h>
#include <xcb-imdkit/imdkit.h>
#include <xcb/xcb.h>

#include <X11/Xlib.h>
#include <X11/keysym.h>

#include "candidate_window.h"
#include "ime_core.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <poll.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

/* ------------------------------------------------------------------ */
/* 全局状态                                                            */
/* ------------------------------------------------------------------ */

constexpr int kPageSize = 9;
constexpr int kMaxCandidates = 64;

struct ImeState {
    std::string buffer;               /* 当前拼音串 */
    std::vector<ImeCandidate> cands;  /* 当前查询结果 */
    int page = 0;                     /* 候选页（从 0 开始） */
    bool utf8 = false;                /* 客户端是否使用 UTF-8 编码 */
};

ImeEngine *g_engine = nullptr;
xcb_im_t *g_im = nullptr;
Display *g_dpy = nullptr;
CandidateWindow g_window;

std::map<xcb_im_input_context_t *, ImeState *> g_states;
std::map<xcb_im_client_t *, bool> g_clientUtf8;
ImeState *g_focused = nullptr;

/* 输入法开关：Ctrl+Space 关闭/开启；关闭时按键全部放行 */
bool g_imeOff = false;
bool g_swallowSpaceRelease = false;

volatile sig_atomic_t g_quit = 0;

/* ------------------------------------------------------------------ */
/* 数据目录 / 引擎                                                     */
/* ------------------------------------------------------------------ */

std::string dirnameOf(const std::string &path) {
    const size_t pos = path.find_last_of('/');
    return pos == std::string::npos ? std::string(".") : path.substr(0, pos);
}

bool fileReadable(const std::string &path) {
    return access(path.c_str(), R_OK) == 0;
}

std::string executableDir() {
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) {
        return {};
    }
    buf[n] = '\0';
    return dirnameOf(buf);
}

std::string resolveDataDir() {
    std::vector<std::string> candidates;
    if (const char *env = std::getenv("DAPENGIME_DATADIR"); env && *env) {
        candidates.emplace_back(env);
    }
    /* 从源码树 build/ 目录运行时优先用仓库自带 data/ */
    const std::string exeDir = executableDir();
    if (!exeDir.empty()) {
        candidates.emplace_back(exeDir + "/data");
        candidates.emplace_back(exeDir + "/../../../../data");
        candidates.emplace_back(exeDir + "/../../../data");
        candidates.emplace_back(exeDir + "/../../data");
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
    return dir + "/user-xim.txt";
}

/* ------------------------------------------------------------------ */
/* 上屏                                                                */
/* ------------------------------------------------------------------ */

void commitText(xcb_im_input_context_t *ic, ImeState *st,
                const std::string &text) {
    if (text.empty()) {
        return;
    }
    if (st->utf8) {
        xcb_im_commit_string(g_im, ic, XCB_XIM_LOOKUP_CHARS, text.data(),
                             static_cast<uint32_t>(text.size()), 0);
        return;
    }
    size_t convertedLen = 0;
    char *compound =
        xcb_utf8_to_compound_text(text.c_str(), text.size(), &convertedLen);
    if (!compound) {
        return;
    }
    xcb_im_commit_string(g_im, ic, XCB_XIM_LOOKUP_CHARS, compound,
                         static_cast<uint32_t>(convertedLen), 0);
    std::free(compound);
}

void hideWindow(ImeState *st) {
    if (g_focused == st) {
        g_window.clear();
    }
}

void clearComposition(xcb_im_input_context_t * /*ic*/, ImeState *st) {
    st->buffer.clear();
    st->cands.clear();
    st->page = 0;
    hideWindow(st);
}

void commitRaw(xcb_im_input_context_t *ic, ImeState *st) {
    if (!st->buffer.empty()) {
        commitText(ic, st, st->buffer);
    }
    clearComposition(ic, st);
}

/* 候选窗锚点：优先用客户端上报的光标位置，否则退回鼠标指针 */
void getAnchor(xcb_im_input_context_t *ic, int *outX, int *outY) {
    int x = 0;
    int y = 0;
    bool ok = false;

    const uint32_t mask = xcb_im_input_context_get_preedit_attr_mask(ic);
    const xcb_im_preedit_attr_t *attr =
        xcb_im_input_context_get_preedit_attr(ic);
    if (attr && (mask & XCB_XIM_XNSpotLocation_MASK)) {
        const xcb_window_t clientWin =
            xcb_im_input_context_get_client_window(ic);
        if (clientWin != XCB_WINDOW_NONE) {
            int rx = 0;
            int ry = 0;
            Window child = 0;
            if (XTranslateCoordinates(g_dpy, clientWin,
                                      DefaultRootWindow(g_dpy),
                                      attr->spot_location.x,
                                      attr->spot_location.y, &rx, &ry,
                                      &child)) {
                x = rx;
                y = ry + 24;
                ok = true;
            }
        }
    }

    if (!ok) {
        Window rootRet = 0;
        Window childRet = 0;
        int winX = 0;
        int winY = 0;
        unsigned int maskRet = 0;
        int rootX = 0;
        int rootY = 0;
        if (XQueryPointer(g_dpy, DefaultRootWindow(g_dpy), &rootRet, &childRet,
                          &rootX, &rootY, &winX, &winY, &maskRet)) {
            x = rootX + 8;
            y = rootY + 22;
        }
    }

    *outX = x;
    *outY = y;
}

void refresh(xcb_im_input_context_t *ic, ImeState *st) {
    if (st->buffer.empty()) {
        clearComposition(ic, st);
        return;
    }

    st->cands.resize(kMaxCandidates);
    int n = ime_query_phrase(g_engine, st->buffer.c_str(), kMaxCandidates,
                             st->cands.data());
    if (n < 0) {
        n = 0;
    }
    st->cands.resize(static_cast<size_t>(n));

    const int pages = std::max(1, (n + kPageSize - 1) / kPageSize);
    if (st->page >= pages) {
        st->page = pages - 1;
    }
    if (st->page < 0) {
        st->page = 0;
    }

    const int start = st->page * kPageSize;
    const int end = std::min(n, start + kPageSize);
    std::vector<std::string> items;
    items.reserve(static_cast<size_t>(std::max(0, end - start)));
    for (int i = start; i < end; ++i) {
        items.emplace_back(st->cands[i].word);
    }

    if (g_focused != st) {
        return;
    }

    int ax = 0;
    int ay = 0;
    getAnchor(ic, &ax, &ay);
    g_window.setContent(st->buffer, items, st->page + 1, pages);
    g_window.moveTo(ax, ay);
}

void commitCandidate(xcb_im_input_context_t *ic, ImeState *st, int index) {
    if (index < 0 || index >= static_cast<int>(st->cands.size())) {
        return;
    }
    const ImeCandidate cand = st->cands[index];
    int consume = cand.pinyin_len > 0 ? cand.pinyin_len
                                      : static_cast<int>(st->buffer.size());
    consume = std::min(consume, static_cast<int>(st->buffer.size()));

    ime_learn(g_engine, st->buffer.substr(0, static_cast<size_t>(consume)).c_str(),
              cand.word, 1.0f);
    commitText(ic, st, cand.word);

    st->buffer.erase(0, static_cast<size_t>(consume));
    st->page = 0;
    st->cands.clear();
    if (st->buffer.empty()) {
        hideWindow(st);
    } else {
        refresh(ic, st);
    }
}

/* ------------------------------------------------------------------ */
/* 按键处理                                                            */
/* ------------------------------------------------------------------ */

KeySym lookupKeysym(const xcb_key_press_event_t *ev) {
    XKeyEvent xe;
    std::memset(&xe, 0, sizeof(xe));
    xe.display = g_dpy;
    xe.keycode = ev->detail;
    xe.state = ev->state;
    return XLookupKeysym(&xe, 0);
}

bool isLetter(KeySym sym) {
    return (sym >= XK_a && sym <= XK_z) || (sym >= XK_A && sym <= XK_Z);
}

char letterChar(KeySym sym) {
    return sym <= XK_z ? static_cast<char>('a' + (sym - XK_a))
                       : static_cast<char>('a' + (sym - XK_A));
}

int digitOf(KeySym sym) {
    if (sym >= XK_1 && sym <= XK_9) {
        return static_cast<int>(sym - XK_1) + 1;
    }
    if (sym >= XK_KP_1 && sym <= XK_KP_9) {
        return static_cast<int>(sym - XK_KP_1) + 1;
    }
    return 0;
}

void changePage(xcb_im_input_context_t *ic, ImeState *st, int delta) {
    const int pages =
        std::max(1, (static_cast<int>(st->cands.size()) + kPageSize - 1) /
                        kPageSize);
    const int next = st->page + delta;
    if (next < 0 || next >= pages || next == st->page) {
        return;
    }
    st->page = next;
    refresh(ic, st);
}

void toggleImeOff(xcb_im_input_context_t *ic, ImeState *st) {
    g_imeOff = !g_imeOff;
    if (g_imeOff) {
        /* 关闭前把还没上屏的拼音原样送出，避免丢输入 */
        if (!st->buffer.empty()) {
            commitRaw(ic, st);
        }
    } else {
        hideWindow(st);
    }
}

void handleKey(xcb_im_input_context_t *ic, ImeState *st,
               xcb_key_press_event_t *ev) {
    const bool isPress = (ev->response_type & ~0x80) == XCB_KEY_PRESS;
    const KeySym sym = lookupKeysym(ev);

    /* Ctrl+Space 关闭/开启输入法；按住产生的重复按键不重复切换 */
    if (sym == XK_space &&
        (g_swallowSpaceRelease ||
         (isPress && (ev->state & XCB_MOD_MASK_CONTROL)))) {
        if (isPress) {
            if (!g_swallowSpaceRelease) {
                toggleImeOff(ic, st);
                g_swallowSpaceRelease = true;
            }
        } else {
            g_swallowSpaceRelease = false;
        }
        return;
    }

    /* 松开事件一律还给客户端 */
    if (!isPress) {
        xcb_im_forward_event(g_im, ic, ev);
        return;
    }

    /* 输入法已关闭：所有按键直接交给客户端 */
    if (g_imeOff) {
        if (!st->buffer.empty()) {
            clearComposition(ic, st);
        }
        xcb_im_forward_event(g_im, ic, ev);
        return;
    }

    /* Ctrl / Alt / Super 组合键不拦截 */
    if (ev->state &
        (XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_1 | XCB_MOD_MASK_4)) {
        if (!st->buffer.empty()) {
            commitRaw(ic, st);
        }
        xcb_im_forward_event(g_im, ic, ev);
        return;
    }

    /* 未在输入状态 */
    if (st->buffer.empty()) {
        if (isLetter(sym)) {
            st->buffer.assign(1, letterChar(sym));
            st->page = 0;
            refresh(ic, st);
            return;
        }
        xcb_im_forward_event(g_im, ic, ev);
        return;
    }

    /* 输入中继续打字母 */
    if (isLetter(sym)) {
        st->buffer.push_back(letterChar(sym));
        st->page = 0;
        refresh(ic, st);
        return;
    }

    switch (sym) {
    case XK_BackSpace:
        if (!st->buffer.empty()) {
            st->buffer.pop_back();
        }
        st->page = 0;
        if (st->buffer.empty()) {
            clearComposition(ic, st);
        } else {
            refresh(ic, st);
        }
        return;
    case XK_space:
    case XK_Tab:
        if (!st->cands.empty()) {
            commitCandidate(ic, st, st->page * kPageSize);
        } else {
            commitRaw(ic, st);
        }
        return;
    case XK_Return:
    case XK_KP_Enter:
        commitRaw(ic, st);
        return;
    case XK_Escape:
        clearComposition(ic, st);
        return;
    case XK_Page_Up:
    case XK_Left:
        changePage(ic, st, -1);
        return;
    case XK_Page_Down:
    case XK_Right:
        changePage(ic, st, +1);
        return;
    default:
        break;
    }

    const int digit = digitOf(sym);
    if (digit >= 1 && digit <= kPageSize) {
        const int index = st->page * kPageSize + (digit - 1);
        if (index < static_cast<int>(st->cands.size())) {
            commitCandidate(ic, st, index);
        }
        return;
    }

    /* 其它按键：先把原始拼音上屏，再把按键交给客户端 */
    commitRaw(ic, st);
    xcb_im_forward_event(g_im, ic, ev);
}

/* ------------------------------------------------------------------ */
/* XIM 回调                                                            */
/* ------------------------------------------------------------------ */

ImeState *ensureState(xcb_im_input_context_t *ic, xcb_im_client_t *client) {
    auto it = g_states.find(ic);
    if (it != g_states.end()) {
        return it->second;
    }
    auto *st = new ImeState();
    auto enc = g_clientUtf8.find(client);
    st->utf8 = enc != g_clientUtf8.end() ? enc->second : false;
    g_states[ic] = st;
    return st;
}

void destroyState(xcb_im_input_context_t *ic) {
    auto it = g_states.find(ic);
    if (it == g_states.end()) {
        return;
    }
    if (g_focused == it->second) {
        g_focused = nullptr;
        g_window.clear();
    }
    delete it->second;
    g_states.erase(it);
}

void imCallback(xcb_im_t * /*im*/, xcb_im_client_t *client,
                xcb_im_input_context_t *ic,
                const xcb_im_packet_header_fr_t *hdr, void * /*frame*/,
                void *arg, void * /*user_data*/) {
    switch (hdr->major_opcode) {
    case XCB_XIM_ENCODING_NEGOTIATION:
        if (arg) {
            const uint16_t index = *static_cast<uint16_t *>(arg);
            if (index != 0) {
                g_clientUtf8[client] = (index == 1); /* 1 = UTF8_STRING */
            }
        }
        return;
    case XCB_XIM_DISCONNECT:
        g_clientUtf8.erase(client);
        return;
    default:
        break;
    }

    if (!ic) {
        return;
    }

    if (hdr->major_opcode == XCB_XIM_CREATE_IC) {
        ensureState(ic, client);
        return;
    }

    ImeState *st = ensureState(ic, client);

    switch (hdr->major_opcode) {
    case XCB_XIM_DESTROY_IC:
        destroyState(ic);
        return;
    case XCB_XIM_SET_IC_VALUES:
        if (g_focused == st && !st->buffer.empty()) {
            int ax = 0;
            int ay = 0;
            getAnchor(ic, &ax, &ay);
            g_window.moveTo(ax, ay);
        }
        return;
    case XCB_XIM_FORWARD_EVENT:
        if (arg) {
            if (g_focused != st) {
                ime_break_context(g_engine);
                g_focused = st;
            }
            handleKey(ic, st, static_cast<xcb_key_press_event_t *>(arg));
        }
        return;
    case XCB_XIM_RESET_IC:
        clearComposition(ic, st);
        ime_break_context(g_engine);
        return;
    case XCB_XIM_SET_IC_FOCUS:
        if (g_focused != st) {
            ime_break_context(g_engine);
            g_focused = st;
            if (!st->buffer.empty()) {
                refresh(ic, st);
            }
        }
        return;
    case XCB_XIM_UNSET_IC_FOCUS:
        if (g_focused == st) {
            g_focused = nullptr;
            g_window.clear();
        }
        return;
    default:
        return;
    }
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

void onSignal(int /*sig*/) { g_quit = 1; }

void printUsage(const char *argv0) {
    std::printf(
        "用法: %s [--help]\n\n"
        "独立 XIM 输入法服务器（不依赖 fcitx/ibus）。\n\n"
        "环境变量:\n"
        "  DAPENGIME_DATADIR   词库目录（含 base.fst/keys.bin/candidates.bin）\n"
        "  DAPENGIME_USERDICT  用户词频文件路径\n"
        "  DAPENG_XIM_NAME     XIM 服务名，默认 dapeng\n\n"
        "客户端使用:\n"
        "  XMODIFIERS=@im=dapeng GTK_IM_MODULE=xim QT_IM_MODULE=xim <程序>\n",
        argv0);
}

} // namespace

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 ||
            std::strcmp(argv[i], "-h") == 0) {
            printUsage(argv[0]);
            return 0;
        }
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGPIPE, SIG_IGN);

    const std::string dataDir = resolveDataDir();
    if (dataDir.empty()) {
        std::fprintf(stderr,
                     "dapeng-xim: 找不到词库目录（base.fst）。\n"
                     "请设置 DAPENGIME_DATADIR 指向 data/ 目录。\n");
        return 1;
    }
    const std::string userDict = resolveUserDict();
    g_engine = ime_open((dataDir + "/base.fst").c_str(),
                        (dataDir + "/keys.bin").c_str(),
                        (dataDir + "/candidates.bin").c_str(),
                        userDict.empty() ? nullptr : userDict.c_str());
    if (!g_engine) {
        const char *err = ime_last_error();
        std::fprintf(stderr, "dapeng-xim: 加载词库失败（%s）: %s\n",
                     dataDir.c_str(), err ? err : "unknown");
        return 1;
    }

    g_dpy = XOpenDisplay(nullptr);
    if (!g_dpy) {
        std::fprintf(stderr, "dapeng-xim: 无法连接 X 显示（DISPLAY 未设置？）\n");
        ime_close(g_engine);
        return 1;
    }
    if (!g_window.init(g_dpy)) {
        std::fprintf(stderr, "dapeng-xim: 候选窗初始化失败\n");
        XCloseDisplay(g_dpy);
        ime_close(g_engine);
        return 1;
    }

    int screenNum = 0;
    xcb_connection_t *conn = xcb_connect(nullptr, &screenNum);
    if (xcb_connection_has_error(conn)) {
        std::fprintf(stderr, "dapeng-xim: 无法连接 X 服务器（xcb）\n");
        g_window.destroy();
        XCloseDisplay(g_dpy);
        ime_close(g_engine);
        return 1;
    }

    xcb_screen_iterator_t screenIter =
        xcb_setup_roots_iterator(xcb_get_setup(conn));
    for (int i = 0; i < screenNum && screenIter.rem; ++i) {
        xcb_screen_next(&screenIter);
    }
    xcb_screen_t *screen = screenIter.data;
    if (!screen) {
        std::fprintf(stderr, "dapeng-xim: 找不到屏幕\n");
        xcb_disconnect(conn);
        g_window.destroy();
        XCloseDisplay(g_dpy);
        ime_close(g_engine);
        return 1;
    }

    const xcb_window_t serverWindow = xcb_generate_id(conn);
    xcb_create_window(conn, XCB_COPY_FROM_PARENT, serverWindow, screen->root,
                      0, 0, 1, 1, 1, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      screen->root_visual, 0, nullptr);

    uint32_t styleArray[] = {
        XCB_IM_PreeditNothing | XCB_IM_StatusNothing,
        XCB_IM_PreeditNothing | XCB_IM_StatusNone,
    };
    xcb_im_styles_t styleList{2, styleArray};

    static char compoundName[] = "COMPOUND_TEXT";
    static char utf8Name[] = "UTF8_STRING";
    static char *encodingArray[] = {compoundName, utf8Name};
    xcb_im_encodings_t encodingList{2, encodingArray};

    xcb_compound_text_init();

    const char *serverName = std::getenv("DAPENG_XIM_NAME");
    if (!serverName || !*serverName) {
        serverName = "dapeng";
    }

    g_im = xcb_im_create(
        conn, screenNum, serverWindow, serverName, XCB_IM_ALL_LOCALES,
        &styleList, nullptr, nullptr, &encodingList,
        XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_KEY_RELEASE, &imCallback,
        nullptr);
    if (!g_im) {
        std::fprintf(stderr, "dapeng-xim: xcb_im_create 失败\n");
        xcb_disconnect(conn);
        g_window.destroy();
        XCloseDisplay(g_dpy);
        ime_close(g_engine);
        return 1;
    }

    xcb_im_set_use_sync_mode(g_im, true);
    if (!xcb_im_open_im(g_im)) {
        std::fprintf(stderr,
                     "dapeng-xim: 启动 XIM 服务失败，名字 %s 可能已被占用。\n"
                     "先退出 fcitx5/ibus 或换 DAPENG_XIM_NAME 再试。\n",
                     serverName);
        xcb_im_destroy(g_im);
        xcb_disconnect(conn);
        g_window.destroy();
        XCloseDisplay(g_dpy);
        ime_close(g_engine);
        return 1;
    }

    std::printf(
        "dapeng XIM 输入法已启动\n"
        "  词库: %s\n"
        "  服务名: %s\n"
        "  客户端使用: XMODIFIERS=@im=%s GTK_IM_MODULE=xim QT_IM_MODULE=xim "
        "<程序>\n",
        dataDir.c_str(), serverName, serverName);
    std::fflush(stdout);

    const int xcbFd = xcb_get_file_descriptor(conn);
    const int xlibFd = ConnectionNumber(g_dpy);
    xcb_flush(conn);

    while (!g_quit) {
        struct pollfd fds[2];
        fds[0].fd = xcbFd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = xlibFd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        const int ready = poll(fds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (fds[0].revents & POLLIN) {
            xcb_generic_event_t *ev = nullptr;
            while ((ev = xcb_poll_for_event(conn)) != nullptr) {
                xcb_im_filter_event(g_im, ev);
                std::free(ev);
            }
            xcb_flush(conn);
        }

        if (fds[1].revents & POLLIN) {
            while (XPending(g_dpy)) {
                XEvent xe;
                XNextEvent(g_dpy, &xe);
                if (xe.type == Expose) {
                    g_window.handleExpose();
                }
            }
        }

        /* 候选窗的 map/unmap/paint 都走 Xlib，必须及时冲刷，
           否则选词后没有后续按键时窗口不会消失 */
        XFlush(g_dpy);

        if (xcb_connection_has_error(conn)) {
            break;
        }
    }

    g_window.clear();
    for (auto &kv : g_states) {
        delete kv.second;
    }
    g_states.clear();

    xcb_im_close_im(g_im);
    xcb_im_destroy(g_im);
    g_im = nullptr;
    xcb_disconnect(conn);

    g_window.destroy();
    XCloseDisplay(g_dpy);
    g_dpy = nullptr;
    ime_close(g_engine);
    g_engine = nullptr;

    return 0;
}

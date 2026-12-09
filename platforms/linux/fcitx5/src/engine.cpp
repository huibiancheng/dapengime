#include "engine.h"

#include <algorithm>
#include <functional>
#include <memory>

#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx/candidatelist.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputpanel.h>
#include <fcitx/text.h>
#include <fcitx/userinterface.h>

#include "ime_config.h"
#include "keymap.h"
#include "paths.h"
#include "punct.h"

namespace dapeng {

namespace {

/* 候选词：fcitx5 的 CandidateWord 是抽象类，选中时回调到引擎上屏 */
class CallbackWord : public fcitx::CandidateWord {
public:
    CallbackWord(fcitx::Text text, std::function<void()> cb)
        : fcitx::CandidateWord(std::move(text)), cb_(std::move(cb)) {}

    void select(fcitx::InputContext * /*ic*/) const override { cb_(); }

private:
    std::function<void()> cb_;
};

void SyncFromCore(State *st) {
    if (!st || !st->session) return;
    st->buffer = ime_session_pinyin(st->session);
    st->cursor = ime_session_cursor(st->session);
}

inline bool isLetter(fcitx::KeySym sym) {
    return sym >= FcitxKey_a && sym <= FcitxKey_z;
}

inline char letterOf(fcitx::KeySym sym) {
    return static_cast<char>('a' + (sym - FcitxKey_a));
}

inline bool hasCtrlOrAlt(const fcitx::Key &key) {
    return key.states().test(fcitx::KeyState::Ctrl) ||
           key.states().test(fcitx::KeyState::Alt);
}

/* UTF-8 字符数：只数首字节，用于自动成词的 2~4 字上限 */
inline int utf8Count(const std::string &s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

} // namespace

void State::clear() {
    if (session) ime_session_reset(session);
    buffer.clear();
    cursor = 0;
    candidates.clear();
    page = 0;
}

Engine::Engine(fcitx::Instance *instance) : instance_(instance) {
    const std::string dir = dictDir();
    const std::string userDir = userDataDir();
    if (!userDir.empty()) {
        cfgPath_ = userDir + "/config.json";
    }
    reloadConfig();

    std::string userDict;
    if (!userDir.empty()) {
        userDict = userDir + "/user.txt";
    }
    core_ = ime_open((dir + "/base.fst").c_str(), (dir + "/keys.bin").c_str(),
                     (dir + "/candidates.bin").c_str(),
                     userDict.empty() ? nullptr : userDict.c_str());
    if (!core_) {
        const char *err = ime_last_error();
        FCITX_ERROR() << "dapengime: ime_open 失败（词典目录 " << dir
                      << "）: " << (err ? err : "unknown");
    } else {
        FCITX_INFO() << "dapengime: 引擎已加载，词典目录 " << dir;
    }
    instance_->inputContextManager().registerProperty("dapengimeState",
                                                      &factory_);
}

Engine::~Engine() {
    if (core_) {
        ime_close(core_);
        core_ = nullptr;
    }
}

void Engine::reloadConfig() {
    ime_config_default(&config_);
    if (!cfgPath_.empty()) {
        ime_config_load(cfgPath_.c_str(), &config_);
    }
}

State *Engine::state(fcitx::InputContext *ic) {
    State *st = ic->propertyFor(&factory_);
    if (st && !st->session && core_) st->session = ime_session_create(core_);
    return st;
}

int Engine::pageSize() const {
    int ps = config_.candidates_per_page;
    if (ps < IME_PAGE_SIZE_MIN) ps = IME_PAGE_SIZE_MIN;
    if (ps > IME_PAGE_SIZE_MAX) ps = IME_PAGE_SIZE_MAX;
    return ps;
}

void Engine::keyEvent(const fcitx::InputMethodEntry & /*entry*/,
                      fcitx::KeyEvent &event) {
    if (event.isRelease() || !core_) {
        return;
    }
    fcitx::InputContext *ic = event.inputContext();
    if (!ic || hasCtrlOrAlt(event.key())) {
        return;
    }

    State *st = state(ic);
    const bool handled = st->buffer.empty()
                             ? handleStart(ic, st, event.key())
                             : handleComposing(ic, st, event.key());
    if (handled) {
        event.filterAndAccept();
    }
}

bool Engine::handleStart(fcitx::InputContext *ic, State *st,
                         const fcitx::Key &key) {
    const fcitx::KeySym sym = key.sym();

    /* 拼音打头 */
    if (isLetter(sym)) {
        if (st->session) {
            ime_session_insert(st->session, std::string(1, letterOf(sym)).c_str());
            SyncFromCore(st);
        }
        st->page = 0;
        refresh(ic, st);
        return true;
    }

    /* 中文模式下标点直接转全角上屏 */
    if (config_.fullwidth_punct && isPunctKey(sym)) {
        std::string text = punctText(sym, &st->dqOpen, &st->sqOpen);
        if (!text.empty()) {
            ic->commitString(text);
            return true;
        }
    }
    return false;
}

bool Engine::handleComposing(fcitx::InputContext *ic, State *st,
                             const fcitx::Key &key) {
    const fcitx::KeySym sym = key.sym();
    const int ps = pageSize();

    /* 继续打字母：插到光标处（←/→ 可以把光标移进拼音中间） */
    if (isLetter(sym)) {
        if (st->session) {
            ime_session_set_cursor(st->session, st->cursor);
            ime_session_insert(st->session, std::string(1, letterOf(sym)).c_str());
            SyncFromCore(st);
        }
        st->page = 0;
        refresh(ic, st);
        return true;
    }

    if (sym == FcitxKey_BackSpace) {
        if (!st->session) return true;
        ime_session_set_cursor(st->session, st->cursor);
        ImeBackspaceResult b;
        const int kind = ime_session_backspace(st->session, &b);
        (void)b;  /* 动作类型由 core 决定；外壳只需恢复镜像并刷新 preedit */
        SyncFromCore(st);
        st->page = 0;
        if (st->buffer.empty()) {
            clearComposition(ic, st);
        } else {
            refresh(ic, st);
        }
        return true;
    }

    if (sym == FcitxKey_space) {
        if (!st->candidates.empty()) {
            commitCandidate(ic, st, st->page * ps);
        } else {
            commitRaw(ic, st);
        }
        return true;
    }

    if (sym == FcitxKey_Tab) {
        /* 强制逐字上屏：先按第一个候选走，后续可在此改成"只吃一个字" */
        if (!st->candidates.empty()) {
            commitCandidate(ic, st, st->page * ps);
        }
        return true;
    }

    if (sym == FcitxKey_Return || sym == FcitxKey_KP_Enter) {
        commitRaw(ic, st);
        return true;
    }

    if (sym == FcitxKey_Escape) {
        clearComposition(ic, st);
        return true;
    }

    /* 数字选词 */
    const int digit = key.digit();
    if (digit >= 1 && digit <= ps) {
        const int index = st->page * ps + (digit - 1);
        if (index < static_cast<int>(st->candidates.size())) {
            commitCandidate(ic, st, index);
        }
        return true;
    }

    /* 翻页：配置里的键 + PageUp/PageDown 永远保留 */
    const char *neutral = neutralKeyName(sym);
    const bool prevByCfg =
        neutral && ime_config_has_key(config_.page_prev_keys, neutral);
    const bool nextByCfg =
        neutral && ime_config_has_key(config_.page_next_keys, neutral);

    /* 光标在拼音里左右移动（和 fcitx5-pinyin 一致）：←/→ 没有被配成翻页键时生效 */
    if (sym == FcitxKey_Left && !prevByCfg) {
        if (st->cursor > 0) {
            --st->cursor;
            refresh(ic, st);
        }
        return true;
    }
    if (sym == FcitxKey_Right && !nextByCfg) {
        if (st->cursor < static_cast<int>(st->buffer.size())) {
            ++st->cursor;
            refresh(ic, st);
        }
        return true;
    }

    if (sym == FcitxKey_Page_Up || prevByCfg) {
        if (st->page > 0) {
            --st->page;
            refresh(ic, st);
        }
        return true;
    }
    if (sym == FcitxKey_Page_Down || nextByCfg) {
        const int pages = static_cast<int>((st->candidates.size() + ps - 1) / ps);
        if (st->page + 1 < pages) {
            ++st->page;
            refresh(ic, st);
        }
        return true;
    }

    /* 打字中按标点：先把当前首选上屏，再输出标点 */
    if (config_.fullwidth_punct && isPunctKey(sym)) {
        std::string text = punctText(sym, &st->dqOpen, &st->sqOpen);
        if (!text.empty()) {
            if (!st->candidates.empty()) {
                commitCandidate(ic, st, st->page * ps);
            } else {
                commitRaw(ic, st);
            }
            ic->commitString(text);
            return true;
        }
    }
    return false;
}

void Engine::refresh(fcitx::InputContext *ic, State *st) {
    const int kMaxCandidates = 64;
    st->candidates.resize(kMaxCandidates);
    /* 查询、排序、过滤全在 core 会话里 */
    int n = st->session
                ? ime_session_query(st->session, st->candidates.data(), kMaxCandidates)
                : 0;
    if (n < 0) {
        n = 0;
    }
    st->candidates.resize(n);

    const int ps = pageSize();
    const int pages = std::max(1, (n + ps - 1) / ps);
    if (st->page >= pages) {
        st->page = pages - 1;
    }

    fcitx::Text preedit;
    preedit.append(st->buffer);
    /* 预编辑栏光标跟着 buffer 光标走：用户点/←→ 到中间后插入删除都在那里 */
    int cur = st->cursor;
    if (cur < 0) cur = 0;
    if (cur > static_cast<int>(st->buffer.size())) {
        cur = static_cast<int>(st->buffer.size());
    }
    st->cursor = cur;
    preedit.setCursor(cur);
    ic->inputPanel().setPreedit(preedit);
    ic->inputPanel().setClientPreedit(preedit);

    if (n == 0) {
        ic->inputPanel().setCandidateList(nullptr);
        ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        return;
    }

    auto list = std::make_unique<fcitx::CommonCandidateList>();
    fcitx::KeyList selectionKeys;
    for (int i = 0; i < ps; ++i) {
        selectionKeys.emplace_back(
            static_cast<fcitx::KeySym>(FcitxKey_1 + i));
    }
    list->setSelectionKey(selectionKeys);
    list->setPageSize(ps);

    const int start = st->page * ps;
    const int end = std::min(n, start + ps);
    for (int i = start; i < end; ++i) {
        fcitx::Text text;
        text.append(st->candidates[i].word);
        list->append<CallbackWord>(
            text, [this, ic, i]() { commitCandidate(ic, state(ic), i); });
    }

    ic->inputPanel().setCandidateList(std::move(list));
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

void Engine::commitCandidate(fcitx::InputContext *ic, State *st, int index) {
    if (index < 0 || index >= static_cast<int>(st->candidates.size())) {
        return;
    }
    if (!st->session) return;
    const std::string word = st->candidates[(size_t)index].word;
    ime_session_set_cursor(st->session, st->cursor);

    /* 学词判定、成词链、缓冲推进全部在 core，外壳只管把文本写上屏 */
    ImeSessionResult r;
    if (!ime_session_select(st->session, index, &r)) return;
    SyncFromCore(st);
    st->page = 0;
    st->candidates.clear();

    if (r.kind == IME_SEL_COMMITTED) {
        ic->commitString(r.text);   /* core 给出完整上屏文本 */
        clearComposition(ic, st);
    } else {
        ic->commitString(word);     /* 只上屏本次选中的词，剩余拼音留在 preedit */
        refresh(ic, st);
    }
}

void Engine::commitRaw(fcitx::InputContext *ic, State *st) {
    if (!st->session) return;
    ImeSessionResult r;
    if (!ime_session_commit_raw(st->session, &r)) return;
    SyncFromCore(st);
    if (r.text[0]) ic->commitString(r.text);
    clearComposition(ic, st);
}

void Engine::clearComposition(fcitx::InputContext *ic, State *st) {
    st->clear();
    ic->inputPanel().reset();
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

void Engine::reset(const fcitx::InputMethodEntry & /*entry*/,
                   fcitx::InputContextEvent &event) {
    if (core_) {
        ime_break_context(core_);
    }
    if (fcitx::InputContext *ic = event.inputContext()) {
        clearComposition(ic, state(ic));
    }
}

void Engine::deactivate(const fcitx::InputMethodEntry &entry,
                        fcitx::InputContextEvent &event) {
    reset(entry, event);
}

} // namespace dapeng

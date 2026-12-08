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
    buffer.clear();
    cursor = 0;
    candidates.clear();
    page = 0;
    learnChainWord.clear();
    learnChainPinyin.clear();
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
    return ic->propertyFor(&factory_);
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
        st->buffer.assign(1, letterOf(sym));
        st->cursor = 1;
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
        if (st->cursor < 0) st->cursor = 0;
        if (st->cursor > static_cast<int>(st->buffer.size())) {
            st->cursor = static_cast<int>(st->buffer.size());
        }
        st->buffer.insert(st->buffer.begin() + st->cursor, letterOf(sym));
        ++st->cursor;
        st->page = 0;
        refresh(ic, st);
        return true;
    }

    if (sym == FcitxKey_BackSpace) {
        if (!st->buffer.empty()) {
            if (st->cursor > 0) {
                st->buffer.erase(st->cursor - 1, 1);
                --st->cursor;
            } else {
                /* 光标已在拼音最前面：不再动后面的字母 */
                return true;
            }
        }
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
    /* 统一入口：声母整句 → 整句 → 整词 → 混拼，策略在 core 内固定 */
    int n = ime_query_unified(core_, st->buffer.c_str(), kMaxCandidates,
                              st->candidates.data());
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
    const ImeCandidate cand = st->candidates[index];
    /* pinyin_len 为负 = 拼音对不上（Prefix 扩展/拼错纠正/模糊命中）：
       按绝对值吃掉字母，但不学词，否则选错一次就把错误词钉进用户库。 */
    const bool learnable = cand.pinyin_len >= 0;
    int consume = cand.pinyin_len;
    if (consume < 0) consume = -consume;
    if (consume <= 0) consume = static_cast<int>(st->buffer.size());
    consume = std::min<int>(consume, static_cast<int>(st->buffer.size()));

    std::string py = st->buffer.substr(0, static_cast<size_t>(consume));
    const std::string word(cand.word);
    bool abbrev_hit = false;
    if (learnable) {
        /* 候选吃完整串纯字母输入 → 声母整句结果，按解出的词序列记 bigram */
        bool all_letters = consume == static_cast<int>(st->buffer.size());
        for (char c : st->buffer) {
            if (c < 'a' || c > 'z') {
                all_letters = false;
                break;
            }
        }
        if (all_letters) {
            ime_learn_abbrev_sentence(core_, py.c_str(), cand.word, 1.0f);
            abbrev_hit = true;
        } else {
            ime_learn(core_, py.c_str(), cand.word, 1.0f);
        }
    }

    /* 自动成词（累积式）：逐字选「董」+「思」+「佟」，最后把
       dongsitong→董思佟 整体学进去。旧版只学相邻两字，三字名记不住。 */
    if (learnable && !abbrev_hit) {
        const std::string combo_word = st->learnChainWord + word;
        const std::string combo_py = st->learnChainPinyin + py;
        const int chars = utf8Count(combo_word);
        if (chars == 1) {
            st->learnChainWord = combo_word;
            st->learnChainPinyin = combo_py;
        } else if (chars <= 4 && combo_py.size() <= 32) {
            st->learnChainWord = combo_word;
            st->learnChainPinyin = combo_py;
            ime_learn(core_, combo_py.c_str(), combo_word.c_str(), 1.0f);
        } else {
            st->learnChainWord.clear();
            st->learnChainPinyin.clear();
        }
    } else {
        st->learnChainWord.clear();
        st->learnChainPinyin.clear();
    }

    ic->commitString(cand.word);

    st->buffer.erase(0, static_cast<size_t>(consume));
    /* 被吃掉的段在光标前面时，光标跟着往前挪 */
    st->cursor = st->cursor > consume ? st->cursor - consume : 0;
    if (st->cursor > static_cast<int>(st->buffer.size())) {
        st->cursor = static_cast<int>(st->buffer.size());
    }
    st->page = 0;
    st->candidates.clear();

    if (st->buffer.empty()) {
        clearComposition(ic, st);
    } else {
        refresh(ic, st);
    }
}

void Engine::commitRaw(fcitx::InputContext *ic, State *st) {
    if (!st->buffer.empty()) {
        ic->commitString(st->buffer);
    }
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

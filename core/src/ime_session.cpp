/*
 * ime_session.cpp - 跨平台输入会话
 *
 * 这里收拢所有"输入法逻辑"：缓冲/光标、候选查询排序、选词学词、
 * 逐字成词链、退格决策。平台外壳只做系统接口，不再自己判断。
 */
#include "ime_session.h"
#include "ime_t9.h"
#include "ime_internal.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

int Utf8Chars(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

std::string LowerAscii(const std::string& s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string NoApos(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) if (c != '\'') out.push_back(c);
    return out;
}

/* pinyin_len 数字母，缓冲里可能夹 '；按字母数定位并吃掉紧跟的分隔符 */
size_t CutAfterLetters(const std::string& s, int letters) {
    size_t i = 0;
    int seen = 0;
    while (i < s.size() && seen < letters) {
        if (s[i] != '\'') ++seen;
        ++i;
    }
    if (i < s.size() && s[i] == '\'') ++i;
    return i;
}

bool AllLowerLetters(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (c < 'a' || c > 'z') return false;
    return true;
}

void CopyText(char* dst, size_t cap, const std::string& s) {
    if (!dst || cap == 0) return;
    const size_t n = std::min(s.size(), cap - 1);
    std::memcpy(dst, s.data(), n);
    dst[n] = '\0';
}

/* 唯一一份候选计算逻辑：只看 (eng, raw_pinyin, mode)，不碰会话状态。
   ime_session_query（同步）与 ime_session_query_state（后台快照）共用，
   两条路径的排序/过滤/兜底必须完全一致。 */
int QueryCandidates(ImeEngine* eng, const std::string& raw_pinyin, int mode,
                    int max, ImeCandidate* out) {
    if (!eng || !out || max <= 0 || raw_pinyin.empty()) return 0;

    /* 引擎共享状态串行化：query_state 可能在后台线程跑，与主线程的选词学习
       （DoSelect）并发访问 letter_cache / user_initials / user 词库 / bigram
       等可变状态（见 ime_internal.h 的 ImeEngine::api_mutex 注释）。 */
    std::lock_guard<std::mutex> engine_guard(eng->api_mutex);

    const std::string q = LowerAscii(raw_pinyin);
    int n = 0;
    ImeCandidate buf[256];
    const int cap = std::min(max, 256);

    if (mode == IME_SESSION_EMOJI) {
        n = ime_query_emoji(eng, q.c_str(), cap, buf);
        /* 表情只上屏不学词：负标记让选词路径跳过学习 */
        for (int i = 0; i < n; ++i) {
            buf[i].pinyin_len = -static_cast<int>(NoApos(q).size());
        }
    } else if (mode == IME_SESSION_FUZZY) {
        n = ime_query(eng, q.c_str(), IME_QUERY_FUZZY, 3, cap, buf);
        /* 模糊命中不是这个词的真拼音：负标记，上屏吃整串但不学 */
        for (int i = 0; i < n; ++i) {
            buf[i].pinyin_len = -static_cast<int>(NoApos(q).size());
        }
    } else if (mode == IME_SESSION_CHAR) {
        char syl[32][32];
        const int sn = ime_split_syllables(q.c_str(), syl, 32);
        const char* first = sn > 0 ? syl[0] : q.c_str();
        n = ime_query(eng, first, IME_QUERY_EXACT, 0, cap, buf);
        int m = 0;
        for (int i = 0; i < n; ++i) {
            if (Utf8Chars(buf[i].word) != 1) continue;
            buf[i].pinyin_len = static_cast<int>(std::strlen(first));
            buf[m++] = buf[i];
        }
        n = m;
    } else if (ime::T9IsDigitString(q.c_str())) {
        /* 九宫格：缓冲全是 2..9 的数字，说明用户在按九宫格键盘。
           这里不区分模式，全键盘收到数字串也走同一条路，外壳不用管。 */
        n = ime_query_t9(eng, q.c_str(), cap, buf);
        if (n < 0) n = 0;
    } else {
        n = ime_query_unified(eng, q.c_str(), cap, buf);
        if (n < 0) n = 0;
        /* 纯英文候选（eng.bin 的 a-z 词条）只上屏、不学词：用户词库的键是
           拼音，"code→code" 学进去查询端也浮现不回来，只会往 user.txt 堆
           死条目；而且整串英文会被 ime_is_sentence_commit 误判成整句简拼，
           走错学词路径。负号保留消耗字母数（DoSelect 取绝对值），与表情/
           模糊命中的负标记同一约定。 */
        for (int i = 0; i < n; ++i) {
            if (buf[i].pinyin_len > 0 && AllLowerLetters(buf[i].word)) {
                buf[i].pinyin_len = -buf[i].pinyin_len;
            }
        }
        if (n == 0 && q.size() >= 3) {
            n = ime_query(eng, q.c_str(), IME_QUERY_FUZZY, 3, cap, buf);
            for (int i = 0; i < n; ++i) {
                buf[i].pinyin_len = -static_cast<int>(NoApos(q).size());
            }
        }
    }
    if (n > cap) n = cap;
    for (int i = 0; i < n; ++i) out[i] = buf[i];
    return n;
}

}  // namespace

struct ImeSession {
    explicit ImeSession(ImeEngine* e) : eng(e) {}
    ImeEngine* eng;

    int mode = IME_SESSION_NORMAL;
    std::string pinyin;         /* 原样大小写的拼音缓冲 */
    int cursor = 0;             /* 光标在 pinyin 中的字节位置 */
    std::string committed;      /* 已选中的中文，composition 结束前留在 preedit */
    std::vector<ImeCandidate> cands;

    /* 逐字成词链：与 history 分开，退格撤销逐词回退，学词时整体记 */
    std::string chain_word;
    std::string chain_py;

    /* (已选词, 消耗的原始拼音)，撤销时把拼音还回缓冲 */
    std::vector<std::pair<std::string, std::string> > history;

    void Reset() {
        mode = IME_SESSION_NORMAL;
        pinyin.clear();
        cursor = 0;
        committed.clear();
        cands.clear();
        chain_word.clear();
        chain_py.clear();
        history.clear();
    }

    void ResetChain() {
        chain_word.clear();
        chain_py.clear();
    }

    /* 选词后的共同收尾：更新缓冲/光标/模式，产出 preedit 或上屏文本 */
    void Finish(int kind, const std::string& raw_commit,
                ImeSessionResult* out) const {
        if (!out) return;
        std::memset(out, 0, sizeof(*out));
        out->kind = kind;
        if (kind == IME_SEL_COMMITTED) {
            CopyText(out->text, sizeof(out->text), raw_commit);
            out->cursor = 0;
        } else {
            const std::string pre = committed + pinyin;
            CopyText(out->text, sizeof(out->text), pre);
            CopyText(out->pinyin, sizeof(out->pinyin), pinyin);
            out->cursor = static_cast<int>(committed.size() + cursor);
        }
    }
};

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

IME_API ImeSession* ime_session_create(ImeEngine* eng) {
    return new ImeSession(eng);
}

IME_API void ime_session_close(ImeSession* s) {
    delete s;
}

IME_API void ime_session_reset(ImeSession* s) {
    if (s) s->Reset();
}

IME_API void ime_session_set_mode(ImeSession* s, int mode) {
    if (!s) return;
    s->mode = (mode == IME_SESSION_CHAR || mode == IME_SESSION_FUZZY ||
               mode == IME_SESSION_EMOJI)
                  ? mode : IME_SESSION_NORMAL;
    s->cursor = static_cast<int>(s->pinyin.size());
}

IME_API int ime_session_mode(const ImeSession* s) {
    return s ? s->mode : IME_SESSION_NORMAL;
}

IME_API void ime_session_insert(ImeSession* s, const char* ascii) {
    if (!s || !ascii || !*ascii) return;
    const std::string add(ascii);
    if (s->cursor < 0) s->cursor = 0;
    if (s->cursor > (int)s->pinyin.size()) s->cursor = (int)s->pinyin.size();
    s->pinyin.insert((size_t)s->cursor, add);
    s->cursor += (int)add.size();
    s->mode = IME_SESSION_NORMAL;
}

IME_API void ime_session_set_cursor(ImeSession* s, int cursor) {
    if (!s) return;
    if (cursor < 0) cursor = 0;
    if (cursor > (int)s->pinyin.size()) cursor = (int)s->pinyin.size();
    s->cursor = cursor;
}

IME_API int ime_session_cursor(const ImeSession* s) {
    return s ? s->cursor : 0;
}

IME_API const char* ime_session_pinyin(const ImeSession* s) {
    return s ? s->pinyin.c_str() : "";
}

IME_API const char* ime_session_committed(const ImeSession* s) {
    return s ? s->committed.c_str() : "";
}

IME_API int ime_session_empty(const ImeSession* s) {
    return !s || s->pinyin.empty();
}

IME_API int ime_session_has_undo(const ImeSession* s) {
    return s && !s->history.empty() && !s->pinyin.empty() ? 1 : 0;
}

IME_API const char* ime_session_learn_chain_word(const ImeSession* s) {
    return s ? s->chain_word.c_str() : "";
}

IME_API const char* ime_session_learn_chain_pinyin(const ImeSession* s) {
    return s ? s->chain_py.c_str() : "";
}

/* ------------------------------------------------------------------ */
/* 判据与查询                                                          */
/* ------------------------------------------------------------------ */

IME_API int ime_is_sentence_commit(const char* word, int consumed, int total) {
    if (!word || consumed <= 0 || total <= 0 || consumed != total) return 0;
    /* 最后一个"单字"即使吃完了整串，也是逐字组词的收尾，
       必须走普通学词并保留成词链，不能当整句把链断掉。 */
    return Utf8Chars(word) >= 2 ? 1 : 0;
}

IME_API int ime_session_query(ImeSession* s, ImeCandidate* out, int max) {
    if (!s || !s->eng || !out || max <= 0 || s->pinyin.empty()) {
        if (s) s->cands.clear();
        return 0;
    }
    const int n = QueryCandidates(s->eng, s->pinyin, s->mode, max, out);
    s->cands.assign(out, out + n);
    return n;
}

IME_API int ime_session_query_state(ImeEngine* eng, const char* pinyin,
                                    int mode, int max_results,
                                    ImeCandidate* out) {
    if (!eng || !pinyin || !out || max_results <= 0) return 0;
    const std::string py(pinyin);
    if (py.empty()) return 0;
    if (mode != IME_SESSION_CHAR && mode != IME_SESSION_FUZZY &&
        mode != IME_SESSION_EMOJI) {
        mode = IME_SESSION_NORMAL;
    }
    return QueryCandidates(eng, py, mode, max_results, out);
}

IME_API void ime_session_set_candidates(ImeSession* s,
                                        const ImeCandidate* cands, int n) {
    if (!s) return;
    if (!cands || n <= 0) {
        s->cands.clear();
        return;
    }
    if (n > 256) n = 256;
    s->cands.assign(cands, cands + n);
}

/* ------------------------------------------------------------------ */
/* 选词                                                                */
/* ------------------------------------------------------------------ */

namespace {

/* select 与 select_with_tail 共用：返回本次要上屏/显示的结果，
 * sentence_learn 写进 out 供测试断言。 */
int DoSelect(ImeSession* s, int index, const char* tail,
             ImeSessionResult* out) {
    if (!s || out == nullptr) return 0;
    std::memset(out, 0, sizeof(*out));
    if (s->cands.empty() || s->pinyin.empty()) return 0;
    if (index < 0 || index >= (int)s->cands.size()) index = 0;

    const ImeCandidate pick = s->cands[(size_t)index];
    const std::string word(pick.word);

    int consumed = pick.pinyin_len;
    const bool learnable = consumed >= 0;
    if (!learnable) consumed = -consumed;
    if (consumed <= 0) consumed = static_cast<int>(s->pinyin.size());
    const size_t cut = CutAfterLetters(s->pinyin, consumed);
    const std::string py_raw = s->pinyin.substr(0, cut);
    std::string py = NoApos(LowerAscii(py_raw));
    const std::string rest = s->pinyin.substr(cut);

    /* 九宫格：缓冲区是数字串，学词要用反查出来的真拼音。用户词库里
       若写进 "7426" 这种键，用户词校验只认拼音，等于白学——下次再按
       同样的数字也不会置顶。 */
    const bool t9_input = ime::T9IsDigitString(py.c_str());
    if (t9_input && s->eng) {
        char real[32] = {0};
        {
            /* 反查内部走 ime_query 精确/前缀查询，持引擎锁与后台查询互斥 */
            std::lock_guard<std::mutex> engine_guard(s->eng->api_mutex);
            if (ime_query_t9_pinyin(s->eng, py.c_str(), word.c_str(),
                                    real, static_cast<int>(sizeof(real))) > 0) {
                py.assign(real);
            }
        }
    }

    const std::string all_letters = NoApos(LowerAscii(s->pinyin));
    const bool sentence =
        learnable && AllLowerLetters(py) &&
        ime_is_sentence_commit(word.c_str(), consumed,
                               static_cast<int>(all_letters.size())) != 0;

    /* 学词决策统一在这里，外壳再也碰不到 ime_learn */
    if (learnable && s->eng) {
        /* 学习写 user 词库 / bigram / 简拼索引失效标记，持引擎锁与后台
           query_state 的读互斥；学习本身很快，持锁时间远小于一次查询。 */
        std::lock_guard<std::mutex> engine_guard(s->eng->api_mutex);
        if (sentence) {
            ime_learn_abbrev_sentence(s->eng, py.c_str(), word.c_str(), 1.0f);
        } else {
            ime_learn(s->eng, py.c_str(), word.c_str(), 1.0f);
        }
    }

    /* 累积式成词：逐字选「董」「思」「佟」，最后一步整体记
     * dongsitong → 董思佟。单字守卫在上面，链不会被最后一步断掉。
     *
     * 九宫格不参与：它一次按完整串、一次上屏一个词，没有"逐字攒"的过程；
     * 真让它攒，链里会混进上一轮的数字串，学出拼音和数字拼接的废键。 */
    if (learnable && !sentence && !t9_input) {
        const std::string combo_word = s->chain_word + word;
        const std::string combo_py = s->chain_py + py;
        const int chars = Utf8Chars(combo_word);
        if (chars == 1) {
            s->chain_word = combo_word;
            s->chain_py = combo_py;
        } else if (chars <= 4 && combo_py.size() <= 32) {
            s->chain_word = combo_word;
            s->chain_py = combo_py;
            if (s->eng) {
                std::lock_guard<std::mutex> engine_guard(s->eng->api_mutex);
                ime_learn(s->eng, combo_py.c_str(), combo_word.c_str(), 1.0f);
            }
        } else {
            s->ResetChain();
        }
    } else {
        s->ResetChain();
    }

    /* history 只在逐字组字时保留；整句/不可学候选清空 */
    if (learnable && !sentence) {
        s->history.push_back(std::make_pair(word, py_raw));
    } else {
        s->history.clear();
    }

    s->committed += word;
    s->cursor = s->cursor > (int)cut ? s->cursor - (int)cut : 0;
    s->pinyin = rest;
    if (s->cursor > (int)s->pinyin.size()) s->cursor = (int)s->pinyin.size();
    s->mode = IME_SESSION_NORMAL;
    s->cands.clear();

    const bool ended = s->pinyin.empty() || tail != nullptr;
    std::string final_text = s->committed;
    if (tail != nullptr) final_text += s->pinyin;
    if (tail != nullptr) final_text += tail;

    if (ended) {
        s->ResetChain();
        s->history.clear();
        s->Reset();
        s->Finish(IME_SEL_COMMITTED, final_text, out);
    } else {
        s->Finish(IME_SEL_COMPOSITION, std::string(), out);
    }
    /* Finish 会清零 out，这两个诊断字段要在它之后写 */
    out->consumed = consumed;
    out->sentence_learn = sentence ? 1 : 0;
    return 1;
}

}  // namespace

IME_API int ime_session_select(ImeSession* s, int index,
                               ImeSessionResult* out) {
    return DoSelect(s, index, nullptr, out);
}

IME_API int ime_session_select_with_tail(ImeSession* s, int index,
                                         const char* tail,
                                         ImeSessionResult* out) {
    return DoSelect(s, index, tail ? tail : "", out);
}

IME_API int ime_session_commit_raw(ImeSession* s, ImeSessionResult* out) {
    if (!s || out == nullptr) return 0;
    const std::string final_text = s->committed + s->pinyin;
    s->Reset();
    s->Finish(IME_SEL_COMMITTED, final_text, out);
    return 1;
}

/* ------------------------------------------------------------------ */
/* 退格                                                                */
/* ------------------------------------------------------------------ */

IME_API int ime_session_backspace(ImeSession* s, ImeBackspaceResult* out) {
    if (!s || out == nullptr) return IME_BACK_NONE;
    std::memset(out, 0, sizeof(*out));
    const int len = static_cast<int>(s->pinyin.size());

    /* 光标还在拼音中间：只删光标前那个字母，不碰已选词 */
    if (len > 0 && s->cursor < len) {
        if (s->cursor > 0) {
            s->pinyin.erase((size_t)(s->cursor - 1), 1);
            --s->cursor;
        }
        out->kind = IME_BACK_DELETE_PINYIN;
        out->composition_active = 1;
        return out->kind;
    }

    /* 还有拼音 + 有已选词：整体撤销最后一个词，把拼音放回缓冲继续编辑 */
    if (len > 0 && !s->history.empty()) {
        const std::pair<std::string, std::string> last = s->history.back();
        s->history.pop_back();
        const std::string& w = last.first;
        if (s->committed.size() >= w.size()) {
            s->committed.erase(s->committed.size() - w.size());
        }
        s->pinyin = last.second + s->pinyin;
        s->cursor = static_cast<int>(s->pinyin.size());
        s->ResetChain();
        out->kind = IME_BACK_UNDO_WORD;
        CopyText(out->text, sizeof(out->text), s->pinyin);
        out->text_chars = Utf8Chars(w);
        out->cursor = s->cursor;
        out->composition_active = 1;
        return out->kind;
    }

    if (len > 0) {
        s->pinyin.erase((size_t)(len - 1), 1);
        s->cursor = static_cast<int>(s->pinyin.size());
        out->kind = IME_BACK_DELETE_PINYIN;
        out->composition_active = 1;
        if (s->pinyin.empty()) {
            s->Reset();
            out->composition_active = 0;
        }
        return out->kind;
    }

    /* 缓冲空 = composition 已结束：普通删一个字，且旧的已选词历史作废 */
    s->history.clear();
    s->ResetChain();
    out->kind = IME_BACK_END_COMPOSITION;
    out->composition_active = 0;
    return out->kind;
}

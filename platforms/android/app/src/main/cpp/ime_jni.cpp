/*
 * Android JNI 薄壳：把 core 的纯 C 接口暴露给 Java。
 *
 * 设计：
 *   - Java 侧预分配 words/weights/lens 数组，native 直接填，避免每帧构造对象；
 *   - 候选词是 UTF-8，这里解码成 UTF-16 再交给 NewString，
 *     保证 BMP 之外的生僻字（4 字节 UTF-8）也能正确显示；
 *   - 引擎指针用 jlong 保存，生命周期由 Java 的 ImeEngine.close() 控制。
 */

#include <jni.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "ime_core.h"
#include "ime_session.h"

namespace {

/* 作用域内持有 GetStringUTFChars，析构自动释放 */
class UtfChars {
public:
    UtfChars(JNIEnv* env, jstring s) : env_(env), s_(s) {
        c_ = (s != nullptr) ? env->GetStringUTFChars(s, nullptr) : nullptr;
    }
    ~UtfChars() {
        if (c_ != nullptr) env_->ReleaseStringUTFChars(s_, c_);
    }
    const char* get() const { return c_; }

private:
    JNIEnv* env_;
    jstring s_;
    const char* c_ = nullptr;
};

/* UTF-8 → UTF-16（处理代理对），供 NewString 使用 */
std::u16string Utf8ToUtf16(const char* s) {
    std::u16string out;
    if (s == nullptr) return out;
    const unsigned char* p = (const unsigned char*)s;
    const size_t n = std::strlen(s);
    size_t i = 0;
    while (i < n) {
        unsigned c = p[i];
        uint32_t cp = 0;
        int len = 0;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
        else { ++i; continue; }
        if (i + (size_t)len > n) break;
        bool valid = true;
        for (int k = 1; k < len; ++k) {
            const unsigned char cc = p[i + (size_t)k];
            /* 续字节必须是 10xxxxxx。核心侧 IsCjkWord 已挡脏用户词，
               这里再兜一层，避免任何漏网的半行 UTF-8 变成「âr」乱码。 */
            if ((cc & 0xC0) != 0x80) { valid = false; break; }
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        i += (size_t)len;
        if (!valid) continue;
        if (cp <= 0xFFFF) {
            out.push_back((char16_t)cp);
        } else {
            cp -= 0x10000;
            out.push_back((char16_t)(0xD800 + (cp >> 10)));
            out.push_back((char16_t)(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

jstring NewJavaString(JNIEnv* env, const char* utf8) {
    std::u16string u = Utf8ToUtf16(utf8);
    return env->NewString((const jchar*)u.data(), (jsize)u.size());
}

/* UTF-16 → UTF-8（处理代理对，emoji 等 4 字节字符不丢）。
   GetStringUTFChars 给的是 modified UTF-8，4 字节字符会被拆成 6 字节，
   传回核心后选词/学词会写成乱码，所以统一走这里。 */
std::string JavaStringToUtf8(JNIEnv* env, jstring s) {
    std::string out;
    if (s == nullptr) return out;
    const jsize n = env->GetStringLength(s);
    const jchar* p = env->GetStringChars(s, nullptr);
    if (p == nullptr) return out;
    out.reserve((size_t)n);
    for (jsize i = 0; i < n; ++i) {
        uint32_t cp = (uint32_t)p[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
            const uint32_t lo = (uint32_t)p[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                ++i;
            }
        }
        if (cp < 0x80u) {
            out.push_back((char)cp);
        } else if (cp < 0x800u) {
            out.push_back((char)(0xC0u | (cp >> 6)));
            out.push_back((char)(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back((char)(0xE0u | (cp >> 12)));
            out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back((char)(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back((char)(0xF0u | (cp >> 18)));
            out.push_back((char)(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back((char)(0x80u | (cp & 0x3Fu)));
        }
    }
    env->ReleaseStringChars(s, p);
    return out;
}

using QueryFn = int (*)(ImeEngine*, const char*, int, ImeCandidate*);

jint DoQuery(JNIEnv* env, jlong handle, jstring input, jint mode,
             jobjectArray words, jfloatArray weights, jintArray lens) {
    ImeEngine* eng = reinterpret_cast<ImeEngine*>((intptr_t)handle);
    if (eng == nullptr || input == nullptr || words == nullptr ||
        weights == nullptr || lens == nullptr) {
        return 0;
    }

    QueryFn fn = nullptr;
    switch (mode) {
        case 0: fn = ime_query_phrase; break;
        case 1: fn = ime_query_abbrev; break;
        case 2: fn = ime_query_mix; break;
        case 3: fn = ime_query_correct; break;
        case 4: fn = ime_query_sentence; break;
        case 5: fn = ime_query_abbrev_sentence; break;
        case 6: fn = ime_query_unified; break;
        default: return 0;
    }

    UtfChars in(env, input);
    if (in.get() == nullptr) return 0;

    const jsize cap = env->GetArrayLength(words);
    if (cap <= 0) return 0;

    std::vector<ImeCandidate> buf((size_t)cap);
    int n = fn(eng, in.get(), (int)cap, buf.data());
    if (n <= 0) return 0;
    if (n > (int)cap) n = (int)cap;

    std::vector<jfloat> ws((size_t)n);
    std::vector<jint> ls((size_t)n);
    for (int i = 0; i < n; ++i) {
        jstring w = NewJavaString(env, buf[(size_t)i].word);
        env->SetObjectArrayElement(words, i, w);
        env->DeleteLocalRef(w);
        ws[(size_t)i] = (jfloat)buf[(size_t)i].weight;
        ls[(size_t)i] = (jint)buf[(size_t)i].pinyin_len;
    }
    env->SetFloatArrayRegion(weights, 0, n, ws.data());
    env->SetIntArrayRegion(lens, 0, n, ls.data());
    return (jint)n;
}

}  // namespace

extern "C" {

JNIEXPORT jlong JNICALL
Java_com_dapeng_ime_ImeEngine_nativeOpen(JNIEnv* env, jclass,
                                         jstring fst, jstring keys,
                                         jstring cand, jstring user) {
    UtfChars f(env, fst), k(env, keys), c(env, cand), u(env, user);
    if (f.get() == nullptr || k.get() == nullptr || c.get() == nullptr) {
        return 0;
    }
    ImeEngine* eng = ime_open(f.get(), k.get(), c.get(), u.get());
    return (jlong)(intptr_t)eng;
}

JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeEngine_nativeQuery(JNIEnv* env, jclass, jlong handle,
                                          jstring input, jint mode,
                                          jobjectArray words, jfloatArray weights,
                                          jintArray lens) {
    return DoQuery(env, handle, input, mode, words, weights, lens);
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeEngine_nativeLearn(JNIEnv* env, jclass, jlong handle,
                                          jstring pinyin, jstring word,
                                          jfloat delta) {
    ImeEngine* eng = reinterpret_cast<ImeEngine*>((intptr_t)handle);
    if (eng == nullptr || pinyin == nullptr || word == nullptr) return;
    UtfChars py(env, pinyin), w(env, word);
    if (py.get() == nullptr || w.get() == nullptr) return;
    ime_learn(eng, py.get(), w.get(), delta);
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeEngine_nativeLearnAbbrevSentence(
        JNIEnv* env, jclass, jlong handle, jstring initials, jstring word,
        jfloat delta) {
    ImeEngine* eng = reinterpret_cast<ImeEngine*>((intptr_t)handle);
    if (eng == nullptr || initials == nullptr || word == nullptr) return;
    UtfChars in(env, initials), w(env, word);
    if (in.get() == nullptr || w.get() == nullptr) return;
    ime_learn_abbrev_sentence(eng, in.get(), w.get(), delta);
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeEngine_nativeBreakContext(JNIEnv*, jclass, jlong handle) {
    ImeEngine* eng = reinterpret_cast<ImeEngine*>((intptr_t)handle);
    if (eng != nullptr) ime_break_context(eng);
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeEngine_nativeClose(JNIEnv*, jclass, jlong handle) {
    ImeEngine* eng = reinterpret_cast<ImeEngine*>((intptr_t)handle);
    if (eng != nullptr) ime_close(eng);
}

/* ------------------------------------------------------------------ */
/* ImeSession：输入法逻辑全在 core，JNI 只做数据搬运                   */
/* ------------------------------------------------------------------ */

namespace {
ImeSession* SessionOf(jlong h) {
    return reinterpret_cast<ImeSession*>((intptr_t)h);
}

void PutString(JNIEnv* env, jobjectArray arr, int i, const char* s) {
    if (s == nullptr) return;
    const std::u16string u = Utf8ToUtf16(s);
    jstring js = env->NewString(reinterpret_cast<const jchar*>(u.data()), (jsize)u.size());
    env->SetObjectArrayElement(arr, i, js);
    env->DeleteLocalRef(js);
}

void PutInt(JNIEnv* env, jintArray arr, int i, int v) {
    jint x = (jint)v;
    env->SetIntArrayRegion(arr, i, 1, &x);
}
}  // namespace

JNIEXPORT jlong JNICALL
Java_com_dapeng_ime_ImeSession_nativeCreate(JNIEnv*, jclass, jlong eng) {
    return (jlong)(intptr_t)ime_session_create(
        reinterpret_cast<ImeEngine*>((intptr_t)eng));
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeSession_nativeClose(JNIEnv*, jclass, jlong h) {
    ime_session_close(SessionOf(h));
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeSession_nativeReset(JNIEnv*, jclass, jlong h) {
    ime_session_reset(SessionOf(h));
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeSession_nativeSetMode(JNIEnv*, jclass, jlong h, jint m) {
    ime_session_set_mode(SessionOf(h), (int)m);
}

JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeSession_nativeMode(JNIEnv*, jclass, jlong h) {
    return ime_session_mode(SessionOf(h));
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeSession_nativeInsert(JNIEnv* env, jclass, jlong h, jstring s) {
    UtfChars a(env, s);
    if (a.get() != nullptr) ime_session_insert(SessionOf(h), a.get());
}

JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeSession_nativeSetCursor(JNIEnv*, jclass, jlong h, jint c) {
    ime_session_set_cursor(SessionOf(h), (int)c);
}

JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeSession_nativeCursor(JNIEnv*, jclass, jlong h) {
    return ime_session_cursor(SessionOf(h));
}

JNIEXPORT jstring JNICALL
Java_com_dapeng_ime_ImeSession_nativePinyin(JNIEnv* env, jclass, jlong h) {
    const std::u16string u = Utf8ToUtf16(ime_session_pinyin(SessionOf(h)));
    return env->NewString(reinterpret_cast<const jchar*>(u.data()), (jsize)u.size());
}

JNIEXPORT jstring JNICALL
Java_com_dapeng_ime_ImeSession_nativeCommitted(JNIEnv* env, jclass, jlong h) {
    const std::u16string u = Utf8ToUtf16(ime_session_committed(SessionOf(h)));
    return env->NewString(reinterpret_cast<const jchar*>(u.data()), (jsize)u.size());
}

JNIEXPORT jboolean JNICALL
Java_com_dapeng_ime_ImeSession_nativeEmpty(JNIEnv*, jclass, jlong h) {
    return ime_session_empty(SessionOf(h)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_dapeng_ime_ImeSession_nativeHasUndo(JNIEnv*, jclass, jlong h) {
    return ime_session_has_undo(SessionOf(h)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeSession_nativeQuery(JNIEnv* env, jclass, jlong h,
                                           jobjectArray words, jfloatArray weights,
                                           jintArray lens) {
    const jsize max = env->GetArrayLength(words);
    if (max <= 0) return 0;
    std::vector<ImeCandidate> buf((size_t)max);
    const int n = ime_session_query(SessionOf(h), buf.data(), (int)max);
    for (int i = 0; i < n; ++i) {
        PutString(env, words, i, buf[(size_t)i].word);
        jfloat w = buf[(size_t)i].weight;
        env->SetFloatArrayRegion(weights, i, 1, &w);
        PutInt(env, lens, i, buf[(size_t)i].pinyin_len);
    }
    return n;
}

/* 后台线程用的纯快照查询：只传引擎句柄 + (拼音, 模式)，不碰会话状态 */
JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeSession_nativeQueryState(JNIEnv* env, jclass, jlong engHandle,
                                                jstring input, jint mode,
                                                jobjectArray words, jfloatArray weights,
                                                jintArray lens) {
    ImeEngine* eng = reinterpret_cast<ImeEngine*>((intptr_t)engHandle);
    if (eng == nullptr || input == nullptr || words == nullptr ||
        weights == nullptr || lens == nullptr) {
        return 0;
    }
    const jsize max = env->GetArrayLength(words);
    if (max <= 0) return 0;
    UtfChars in(env, input);
    if (in.get() == nullptr) return 0;
    std::vector<ImeCandidate> buf((size_t)max);
    int n = ime_session_query_state(eng, in.get(), (int)mode, (int)max, buf.data());
    if (n <= 0) return 0;
    if (n > (int)max) n = (int)max;
    for (int i = 0; i < n; ++i) {
        PutString(env, words, i, buf[(size_t)i].word);
        jfloat w = (jfloat)buf[(size_t)i].weight;
        env->SetFloatArrayRegion(weights, i, 1, &w);
        PutInt(env, lens, i, buf[(size_t)i].pinyin_len);
    }
    return (jint)n;
}

/* 把后台查询结果装回会话候选表，供随后主线程的 select(index) 使用 */
JNIEXPORT void JNICALL
Java_com_dapeng_ime_ImeSession_nativeSetCandidates(JNIEnv* env, jclass, jlong h,
                                                   jobjectArray words,
                                                   jfloatArray weights,
                                                   jintArray lens, jint count) {
    ImeSession* s = SessionOf(h);
    if (s == nullptr) return;
    if (words == nullptr || weights == nullptr || lens == nullptr || count <= 0) {
        ime_session_set_candidates(s, nullptr, 0);
        return;
    }
    if (count > 256) count = 256;
    std::vector<ImeCandidate> buf((size_t)count);
    std::vector<jfloat> ws((size_t)count);
    std::vector<jint> ls((size_t)count);
    env->GetFloatArrayRegion(weights, 0, count, ws.data());
    env->GetIntArrayRegion(lens, 0, count, ls.data());
    for (int i = 0; i < count; ++i) {
        std::memset(&buf[(size_t)i], 0, sizeof(ImeCandidate));
        jstring w = (jstring)env->GetObjectArrayElement(words, i);
        const std::string u = JavaStringToUtf8(env, w);
        if (w != nullptr) env->DeleteLocalRef(w);
        const size_t cap = sizeof(buf[(size_t)i].word) - 1;
        const size_t len = std::min(u.size(), cap);
        if (len > 0) std::memcpy(buf[(size_t)i].word, u.data(), len);
        buf[(size_t)i].word[len] = '\0';
        buf[(size_t)i].weight = (float)ws[(size_t)i];
        buf[(size_t)i].pinyin_len = (int)ls[(size_t)i];
    }
    ime_session_set_candidates(s, buf.data(), (int)count);
}

JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeSession_nativeSelect(JNIEnv* env, jclass, jlong h,
                                            jint index, jobjectArray texts,
                                            jintArray ints) {
    ImeSessionResult r;
    if (!ime_session_select(SessionOf(h), (int)index, &r)) return 0;
    PutString(env, texts, 0, r.text);
    PutString(env, texts, 1, r.pinyin);
    PutInt(env, ints, 0, r.cursor);
    PutInt(env, ints, 1, r.consumed);
    PutInt(env, ints, 2, r.sentence_learn);
    return r.kind;
}

JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeSession_nativeSelectWithTail(
        JNIEnv* env, jclass, jlong h, jint index, jstring tail,
        jobjectArray texts, jintArray ints) {
    UtfChars t(env, tail);
    ImeSessionResult r;
    if (!ime_session_select_with_tail(SessionOf(h), (int)index,
                                      t.get() ? t.get() : "", &r)) return 0;
    PutString(env, texts, 0, r.text);
    PutString(env, texts, 1, r.pinyin);
    PutInt(env, ints, 0, r.cursor);
    PutInt(env, ints, 1, r.consumed);
    PutInt(env, ints, 2, r.sentence_learn);
    return r.kind;
}

JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeSession_nativeCommitRaw(JNIEnv* env, jclass, jlong h,
                                               jobjectArray texts, jintArray ints) {
    ImeSessionResult r;
    if (!ime_session_commit_raw(SessionOf(h), &r)) return 0;
    PutString(env, texts, 0, r.text);
    PutString(env, texts, 1, r.pinyin);
    PutInt(env, ints, 0, r.cursor);
    PutInt(env, ints, 1, r.consumed);
    PutInt(env, ints, 2, r.sentence_learn);
    return r.kind;
}

JNIEXPORT jint JNICALL
Java_com_dapeng_ime_ImeSession_nativeBackspace(JNIEnv* env, jclass, jlong h,
                                               jobjectArray texts, jintArray ints) {
    ImeBackspaceResult r;
    const int kind = ime_session_backspace(SessionOf(h), &r);
    PutString(env, texts, 0, r.text);
    PutInt(env, ints, 0, r.text_chars);
    PutInt(env, ints, 1, r.cursor);
    PutInt(env, ints, 2, r.composition_active);
    return kind;
}

JNIEXPORT jboolean JNICALL
Java_com_dapeng_ime_ImeSession_nativeIsSentenceCommit(
        JNIEnv* env, jclass, jstring word, jint consumed, jint total) {
    UtfChars w(env, word);
    if (w.get() == nullptr) return JNI_FALSE;
    return ime_is_sentence_commit(w.get(), (int)consumed, (int)total)
               ? JNI_TRUE : JNI_FALSE;
}

}  // extern "C"

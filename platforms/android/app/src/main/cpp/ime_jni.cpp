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

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "ime_core.h"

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

}  // extern "C"

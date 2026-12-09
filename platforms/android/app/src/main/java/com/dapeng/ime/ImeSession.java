package com.dapeng.ime;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * 统一输入会话的 Java 薄封装。
 *
 * <p>所有输入法逻辑（缓冲、光标、候选排序、学词、成词链、回退决策）都在
 * core 的 ImeSession 里；这里只把 native 结果搬成 Java 对象，供服务层显示。
 */
public final class ImeSession implements AutoCloseable {

    public static final int MODE_NORMAL = 0;
    public static final int MODE_CHAR = 1;
    public static final int MODE_FUZZY = 2;

    public static final int SEL_COMPOSITION = 0;
    public static final int SEL_COMMITTED = 1;

    public static final int BACK_NONE = 0;
    public static final int BACK_UNDO_WORD = 1;
    public static final int BACK_DELETE_PINYIN = 2;
    public static final int BACK_DELETE_TEXT = 3;
    public static final int BACK_END_COMPOSITION = 4;

    public static final class Result {
        public final int kind;
        public final String text;
        public final String pinyin;
        public final int cursor;
        public final int consumed;
        public final boolean sentenceLearn;

        Result(int kind, String text, String pinyin, int cursor,
               int consumed, boolean sentenceLearn) {
            this.kind = kind;
            this.text = text;
            this.pinyin = pinyin;
            this.cursor = cursor;
            this.consumed = consumed;
            this.sentenceLearn = sentenceLearn;
        }
    }

    public static final class BackResult {
        public final int kind;
        public final String text;
        public final int textChars;
        public final int cursor;
        public final boolean compositionActive;

        BackResult(int kind, String text, int textChars, int cursor,
                   boolean compositionActive) {
            this.kind = kind;
            this.text = text;
            this.textChars = textChars;
            this.cursor = cursor;
            this.compositionActive = compositionActive;
        }
    }

    private long ptr;

    public ImeSession(ImeEngine engine) {
        ptr = engine == null ? 0L : nativeCreate(engine.nativeHandle());
    }

    @Override
    public synchronized void close() {
        if (ptr != 0L) {
            nativeClose(ptr);
            ptr = 0L;
        }
    }

    public synchronized void reset() {
        if (ptr != 0L) nativeReset(ptr);
    }

    public synchronized void setMode(int mode) {
        if (ptr != 0L) nativeSetMode(ptr, mode);
    }

    public synchronized int mode() {
        return ptr == 0L ? MODE_NORMAL : nativeMode(ptr);
    }

    public synchronized void insert(String ascii) {
        if (ptr != 0L && ascii != null && !ascii.isEmpty()) nativeInsert(ptr, ascii);
    }

    public synchronized void setCursor(int cursor) {
        if (ptr != 0L) nativeSetCursor(ptr, cursor);
    }

    public synchronized int cursor() {
        return ptr == 0L ? 0 : nativeCursor(ptr);
    }

    public synchronized String pinyin() {
        return ptr == 0L ? "" : str(nativePinyin(ptr));
    }

    public synchronized String committed() {
        return ptr == 0L ? "" : str(nativeCommitted(ptr));
    }

    public synchronized boolean empty() {
        return ptr == 0L || nativeEmpty(ptr);
    }

    public synchronized boolean hasUndo() {
        return ptr != 0L && nativeHasUndo(ptr);
    }

    public synchronized List<ImeEngine.Candidate> query(int max) {
        if (ptr == 0L || max <= 0) return Collections.emptyList();
        String[] words = new String[max];
        float[] weights = new float[max];
        int[] lens = new int[max];
        int n = nativeQuery(ptr, words, weights, lens);
        if (n <= 0) return Collections.emptyList();
        List<ImeEngine.Candidate> out = new ArrayList<>(n);
        for (int i = 0; i < n; ++i) {
            if (words[i] != null) out.add(new ImeEngine.Candidate(words[i], weights[i], lens[i]));
        }
        return out;
    }

    public synchronized Result select(int index) {
        String[] texts = new String[2];
        int[] ints = new int[3];
        return decode(nativeSelect(ptr, index, texts, ints), texts, ints);
    }

    public synchronized Result selectWithTail(int index, String tail) {
        String[] texts = new String[2];
        int[] ints = new int[3];
        return decode(nativeSelectWithTail(ptr, index, tail, texts, ints), texts, ints);
    }

    public synchronized Result commitRaw() {
        String[] texts = new String[2];
        int[] ints = new int[3];
        return decode(nativeCommitRaw(ptr, texts, ints), texts, ints);
    }

    public synchronized BackResult backspace() {
        String[] texts = new String[1];
        int[] ints = new int[3];
        int kind = nativeBackspace(ptr, texts, ints);
        return new BackResult(kind, str(texts[0]), ints[0], ints[1], ints[2] != 0);
    }

    /** 静态判据：dongsitong 最后一个单字「佟」不能当整句，否则成词链断掉 */
    public static boolean isSentenceCommit(String word, int consumed, int total) {
        return nativeIsSentenceCommit(word, consumed, total);
    }

    private static Result decode(int kind, String[] texts, int[] ints) {
        return new Result(kind, str(texts[0]), str(texts[1]), ints[0], ints[1],
                          ints[2] != 0);
    }

    private static String str(String s) {
        return s == null ? "" : s;
    }

    private static native long nativeCreate(long engine);
    private static native void nativeClose(long ptr);
    private static native void nativeReset(long ptr);
    private static native void nativeSetMode(long ptr, int mode);
    private static native int nativeMode(long ptr);
    private static native void nativeInsert(long ptr, String ascii);
    private static native void nativeSetCursor(long ptr, int cursor);
    private static native int nativeCursor(long ptr);
    private static native String nativePinyin(long ptr);
    private static native String nativeCommitted(long ptr);
    private static native boolean nativeEmpty(long ptr);
    private static native boolean nativeHasUndo(long ptr);
    private static native int nativeQuery(long ptr, String[] words, float[] weights, int[] lens);
    private static native int nativeSelect(long ptr, int index, String[] texts, int[] ints);
    private static native int nativeSelectWithTail(long ptr, int index, String tail,
                                                    String[] texts, int[] ints);
    private static native int nativeCommitRaw(long ptr, String[] texts, int[] ints);
    private static native int nativeBackspace(long ptr, String[] texts, int[] ints);
    private static native boolean nativeIsSentenceCommit(String word, int consumed, int total);
}

package com.dapeng.ime;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * 核心引擎的 Java 封装。内部方法 synchronized 在本对象上；
 * 后台快照查询（{@link ImeSession#querySnapshot}）与这里的学词/关闭
 * 共用同一把锁，保证引擎内部缓存不会被并发改写。
 */
public final class ImeEngine implements AutoCloseable {

    public static final int QUERY_PHRASE = 0;   // 分阶段整词
    public static final int QUERY_ABBREV = 1;   // 简拼
    public static final int QUERY_MIX = 2;      // 混拼
    public static final int QUERY_CORRECT = 3;  // 拼错纠正
    public static final int QUERY_SENTENCE = 4; // 整句组句
    public static final int QUERY_ABBREV_SENTENCE = 5; // 声母整句
    public static final int QUERY_UNIFIED = 6; // 统一入口（核心决定合并顺序）

    static {
        // 神经重排的 onnxruntime 运行库先加载（显式加载确保 DT_NEEDED 解析顺序）。
        // 未编重排的构建不依赖它，加载失败可安全忽略；若构建依赖它而库缺失，
        // 下面 loadLibrary("dapengime") 会以 UnsatisfiedLinkError 明确报出。
        try {
            System.loadLibrary("onnxruntime");
        } catch (UnsatisfiedLinkError ignored) {
        }
        System.loadLibrary("dapengime");
    }

    public static final class Candidate {
        public final String word;
        public final float weight;
        public final int pinyinLen;

        Candidate(String word, float weight, int pinyinLen) {
            this.word = word;
            this.weight = weight;
            this.pinyinLen = pinyinLen;
        }
    }

    private long ptr;

    private ImeEngine(long ptr) {
        this.ptr = ptr;
    }

    /** 失败返回 null。user 传 null 表示不启用用户词典。 */
    public static ImeEngine open(String fst, String keys, String cand, String user) {
        long p = nativeOpen(fst, keys, cand, user);
        return p == 0L ? null : new ImeEngine(p);
    }

    public synchronized boolean isOpen() {
        return ptr != 0L;
    }

    /** 供 ImeSession 创建 native 会话；不参与外部 API */
    synchronized long nativeHandle() {
        return ptr;
    }

    public synchronized List<Candidate> query(String input, int mode, int max) {
        if (ptr == 0L || input == null || input.isEmpty() || max <= 0) {
            return Collections.emptyList();
        }
        String[] words = new String[max];
        float[] weights = new float[max];
        int[] lens = new int[max];
        int n = nativeQuery(ptr, input, mode, words, weights, lens);
        if (n <= 0) return Collections.emptyList();
        if (n > max) n = max;
        List<Candidate> out = new ArrayList<>(n);
        for (int i = 0; i < n; ++i) {
            if (words[i] != null) {
                out.add(new Candidate(words[i], weights[i], lens[i]));
            }
        }
        return out;
    }

    public List<Candidate> queryPhrase(String pinyin, int max) {
        return query(pinyin, QUERY_PHRASE, max);
    }

    public List<Candidate> queryAbbrev(String abbrev, int max) {
        return query(abbrev, QUERY_ABBREV, max);
    }

    public List<Candidate> querySentence(String pinyin, int max) {
        return query(pinyin, QUERY_SENTENCE, max);
    }

    public List<Candidate> queryAbbrevSentence(String initials, int max) {
        return query(initials, QUERY_ABBREV_SENTENCE, max);
    }

    /** 所有平台统一走这个：声母整句 → 整句 → 整词 → 混拼，核心内合并去重 */
    public List<Candidate> queryUnified(String input, int max) {
        return query(input, QUERY_UNIFIED, max);
    }

    public synchronized void learnAbbrevSentence(String initials, String sentence) {
        if (ptr != 0L && initials != null && sentence != null) {
            nativeLearnAbbrevSentence(ptr, initials, sentence, 1.0f);
        }
    }

    public synchronized void learn(String pinyin, String word, float delta) {
        if (ptr != 0L && pinyin != null && word != null) {
            nativeLearn(ptr, pinyin, word, delta);
        }
    }

    public synchronized void breakContext() {
        if (ptr != 0L) nativeBreakContext(ptr);
    }

    @Override
    public synchronized void close() {
        if (ptr != 0L) {
            nativeClose(ptr);
            ptr = 0L;
        }
    }

    private static native long nativeOpen(String fst, String keys, String cand, String user);

    private static native int nativeQuery(long handle, String input, int mode,
                                          String[] words, float[] weights, int[] lens);

    private static native void nativeLearn(long handle, String pinyin, String word, float delta);

    private static native void nativeLearnAbbrevSentence(long handle, String initials,
                                                         String sentence, float delta);

    private static native void nativeBreakContext(long handle);

    private static native void nativeClose(long handle);
}

package com.dapeng.ime;

import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * 声韵双拼双键盘的键位与「声母 → 可拼韵母」对照表（纯 Java，不引用 Android 类型）。
 *
 * <p>设计目标：不背字母映射，每个音节两键（声母 → 韵母）或一键（零声母成字韵母）。
 * 第一页按 QWERTY 键盘排布 23 个声母（3 行 8+8+7），第 3 行末尾一个「空」键；
 * 点声母后第二页只列这个声母真正能拼的韵母，点「空」后第二页列零声母成字韵母
 * （2 行 × 5 键），选完拼成一个完整拼音音节送进会话。
 *
 * <p>表里的组合不是手抄的：从 data/keys.bin 里扫出所有「至少有一个单字候选」
 * 的拼音键（共 404 个音节），按声母归并出每个声母可拼的韵母；没有单字候选的
 * 伪组合（如 bua = 不嗄 这类跨音节键）不会出现在韵母页，保证每个键都能出字。
 * 词典数据变化后可用 tools/verify_syllable_layout.py 重新核对。
 */
public final class SyllableLayout {

    private SyllableLayout() {
    }

    /** 「空」键的内部标识：点它进零声母韵母页，不是声母也不是韵母。 */
    public static final String EMPTY_KEY = "";

    /** 第一页第 1 行：QWERTY 上排，8 键（q w zh r t ch sh y）。 */
    public static final String[] ROW1 = {
            "q", "w", "zh", "r", "t", "ch", "sh", "y"
    };

    /** 第一页第 2 行：QWERTY 中排，8 键（s d f g h j k l）。 */
    public static final String[] ROW2 = {
            "s", "d", "f", "g", "h", "j", "k", "l"
    };

    /** 第一页第 3 行：QWERTY 下排，8 键（z x c b n m p + 空键）。 */
    public static final String[] ROW3 = {
            "z", "x", "c", "b", "n", "m", "p", ""
    };

    /** 零声母下能单独成字的韵母（来自词典实际可出字的键，不含无字的 ei/eng）。 */
    public static final String[] ZERO_FINALS = {
            "a", "o", "e", "ai", "ao", "ou", "an", "en", "ang", "er"
    };

    /** 声母顺序（与第一页三行里的声母出现顺序一致），供测试核对。 */
    public static final String[] INITIALS = {
            "q", "w", "zh", "r", "t", "ch", "sh", "y",
            "s", "d", "f", "g", "h", "j", "k", "l",
            "z", "x", "c", "b", "n", "m", "p"
    };

    /** 空键在 Java 源码里的字面量（verify 脚本按 "" 匹配）。 */
    public static final String EMPTY_KEY_LITERAL = "";

    private static final String[] EMPTY = new String[0];

    private static final Map<String, String[]> FINALS;

    static {
        Map<String, String[]> m = new LinkedHashMap<>();
        put(m, "b", "a o i u ai ei ao ie an en in ang eng ing iao ian");
        put(m, "p", "a o i u ai ei ao ou ie an en in ang eng ing iao ian");
        put(m, "m", "a o e i u ai ei ao ou iu ie an en in ang eng ing iao ian");
        put(m, "f", "a o u ei ou an en ang eng");
        put(m, "d", "a e i u ai ei ui ao ou iu ie an en un ang eng ing ong iao ian uo uan");
        put(m, "t", "a e i u ai ui ao ou ie an un ang eng ing ong iao ian uo uan");
        put(m, "n", "a e i u v ai ei ao ou iu ie ve an en in ang eng ing ong iao ian iang uo uan");
        put(m, "l", "a e i u v ai ei ao ou iu ie ve an in un ang eng ing ong ia iao ian iang uo uan");
        put(m, "g", "a e u ai ei ui ao ou an en un ang eng ong ua uo uai uan uang");
        put(m, "k", "a e u ai ui ao ou an en un ang eng ong ua uo uai uan uang");
        put(m, "h", "a e u ai ei ui ao ou an en un ang eng ong ua uo uai uan uang");
        put(m, "j", "i u iu ie in un ing ia iao ian iang iong uan ue");
        put(m, "q", "i u iu ie in un ing ia iao ian iang iong uan ue");
        put(m, "x", "i u iu ie in un ing ia iao ian iang iong uan ue");
        put(m, "zh", "a e i u ai ei ui ao ou an en un ang eng ong ua uo uai uan uang");
        put(m, "ch", "a e i u ai ui ao ou an en un ang eng ong ua uo uai uan uang");
        put(m, "sh", "a e i u ai ei ui ao ou an en un ang eng ua uo uai uan uang");
        put(m, "r", "e i u ui ao ou an en un ang eng ong uo uan");
        put(m, "z", "a e i u ai ei ui ao ou an en un ang eng ong uo uan");
        put(m, "c", "a e i u ai ui ao ou an en un ang eng ong uo uan");
        put(m, "s", "a e i u ai ui ao ou an en un ang eng ong uo uan");
        put(m, "y", "a o e i u ao ou an in un ang ing ong uan ue");
        put(m, "w", "a o u ai ei an en ang eng");
        FINALS = Collections.unmodifiableMap(m);
    }

    private static void put(Map<String, String[]> m, String initial, String finals) {
        m.put(initial, finals.split(" "));
    }

    /** 某个声母第二页要展示的韵母，按易到难排列；未知声母返回空数组。 */
    public static String[] finalsFor(String initial) {
        if (initial == null) return EMPTY;
        String[] f = FINALS.get(initial);
        return f == null ? EMPTY : f;
    }

    /** 该键是不是声母（空键和零声母韵母都不是声母）。 */
    public static boolean isInitial(String key) {
        return key != null && !key.isEmpty() && FINALS.containsKey(key);
    }

    /** 该键是不是「空」键（点它进零声母韵母页）。 */
    public static boolean isEmptyKey(String key) {
        return key == null || key.isEmpty();
    }

    /**
     * 韵母键帽显示文字：n/l 后的 ü 写作 v 才能被引擎识别（lv / nve），
     * 但键帽仍按小学拼音标成 ü / üe，选完由本类转回可输入的 v / ve。
     */
    public static String label(String finalKey) {
        if ("v".equals(finalKey)) return "ü";
        if ("ve".equals(finalKey)) return "üe";
        return finalKey;
    }
}

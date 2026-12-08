package com.dapeng.ime;

/**
 * 回退键决策（纯 Java，不引用任何 Android 类型，便于用 javac + java 直接跑单测）。
 *
 * <p>这里的规则来自一次真实 bug：拼音整串选完、中文已经上屏、缓冲区空了以后，
 * 回退键还走「撤销已选词」分支，于是删一下中文又变回拼音、候选栏重新弹出来。
 * 正确行为分四种，全在 {@link #plan} 里判定，服务层只负责执行，不再自己判断。
 *
 * <p>回归测试：test/android/BackspacePlannerTest.java（配合 test/run_android_tests.sh）。
 */
public final class BackspacePlanner {

    private BackspacePlanner() {
    }

    /** 回退键该做什么。 */
    public enum Kind {
        /** 组字中途：整体撤销最后一个已选词——删掉上屏的中文，把拼音放回缓冲区继续编辑 */
        UNDO_COMMITTED_WORD,
        /** 组字中途：删掉拼音缓冲区里光标前的一个字符 */
        DELETE_PINYIN_CHAR,
        /** 组字中途但光标已在缓冲区最前面：删输入框里 composing 前的一个字符，缓冲区不变 */
        DELETE_TEXT_CHAR,
        /**
         * composition 已经结束（缓冲区为空）：就是普通删一个字。
         * 此时绝不能还原拼音，并且要顺手把已选词历史作废。
         */
        DELETE_TEXT_CHAR_END_COMPOSITION
    }

    /** 决策结果，服务层照着执行。 */
    public static final class Plan {
        public final Kind kind;
        /** 仅 UNDO_COMMITTED_WORD 有值：撤销后缓冲区应恢复成的完整拼音内容 */
        public final String restoredPinyin;
        /** 仅 UNDO_COMMITTED_WORD 有值：要从输入框里删掉的已上屏中文长度 */
        public final int committedChars;

        private Plan(Kind kind, String restoredPinyin, int committedChars) {
            this.kind = kind;
            this.restoredPinyin = restoredPinyin;
            this.committedChars = committedChars;
        }

        @Override
        public String toString() {
            return kind + (restoredPinyin == null ? "" : "(restore=" + restoredPinyin + ")");
        }
    }

    /**
     * 决定这次回退键的行为。
     *
     * @param buffer     当前拼音缓冲区（可能为空串，不可为 null）
     * @param cursor     光标在拼音缓冲区里的位置
     * @param lastWord   本次 composition 里最后选中的中文词，没有则 null
     * @param lastPinyin 该中文词当初对应的拼音，没有则 null
     */
    public static Plan plan(CharSequence buffer, int cursor, String lastWord, String lastPinyin) {
        final int len = buffer == null ? 0 : buffer.length();
        final boolean canUndo = lastWord != null && lastWord.length() > 0
                && lastPinyin != null && lastPinyin.length() > 0;

        /* 只有还在组字（缓冲区里还有拼音）才允许撤销已选词。
           缓冲区一空说明这串拼音已经选完，composition 结束了，
           再撤销就会把上屏的中文又变回拼音——这就是那个 bug。 */
        if (canUndo && len > 0) {
            return new Plan(Kind.UNDO_COMMITTED_WORD, lastPinyin + buffer.toString(), lastWord.length());
        }
        if (len > 0) {
            return new Plan(cursor > 0 ? Kind.DELETE_PINYIN_CHAR : Kind.DELETE_TEXT_CHAR, null, 0);
        }
        return new Plan(Kind.DELETE_TEXT_CHAR_END_COMPOSITION, null, 0);
    }

    /** 缓冲区空时再敲字母＝新的 composition，旧的已选词不该还能被撤销。 */
    public static boolean startsNewComposition(int bufferLength) {
        return bufferLength == 0;
    }
}

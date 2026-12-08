import com.dapeng.ime.BackspacePlanner;
import com.dapeng.ime.BackspacePlanner.Kind;
import com.dapeng.ime.BackspacePlanner.Plan;

/**
 * 回退键行为回归测试（纯 JVM，不依赖 Android 模拟器、不需要 gradle）。
 *
 * <p>守住的核心 bug：拼音整串选完、中文已上屏、缓冲区空了之后按回退键，
 * 必须只是普通删掉一个字，不能把上屏的中文重新变回拼音、让候选栏再弹出来。
 *
 * <p>跑法：test/run_android_tests.sh（或直接 javac + java 本文件）。
 */
public final class BackspacePlannerTest {

    private static int passed = 0;
    private static final java.util.List<String> failures = new java.util.ArrayList<>();

    private static void check(String name, boolean ok, String detail) {
        if (ok) {
            passed++;
            System.out.println("  PASS  " + name);
        } else {
            failures.add(name + "  ←  " + detail);
            System.out.println("  FAIL  " + name + "  ←  " + detail);
        }
    }

    private static void expectKind(String name, Plan p, Kind want, String detail) {
        check(name, p.kind == want, "期望 " + want + "，实际 " + p.kind + (detail == null ? "" : "（" + detail + "）"));
    }

    /* ---------------------------------------------------------------- */
    /* 用例                                                             */
    /* ---------------------------------------------------------------- */

    /** 回归用例：dongsitong → 选「董思佟」上屏 → 缓冲区空 → 回退键只能是删一个字 */
    private static void testBackspaceAfterCommitIsPlainDelete() {
        System.out.println("[1] 上屏后回退键不再还原拼音");

        Plan p = BackspacePlanner.plan("", 0, "董思佟", "dongsitong");
        expectKind("缓冲区空 + 有已选词 → 普通删字", p, Kind.DELETE_TEXT_CHAR_END_COMPOSITION, null);
        check("缓冲区空时不产生恢复拼音", p.restoredPinyin == null, "restoredPinyin=" + p.restoredPinyin);
        check("缓冲区空时不删已选词长度", p.committedChars == 0, "committedChars=" + p.committedChars);

        /* 历史为空（上屏后已经清过）也必须走普通删字 */
        expectKind("缓冲区空 + 无历史 → 普通删字",
                BackspacePlanner.plan("", 0, null, null), Kind.DELETE_TEXT_CHAR_END_COMPOSITION, null);

        /* lastWord 有值但拼音是空串（脏数据）也要挡住，不能拼出怪缓冲区 */
        expectKind("缓冲区空 + 拼音为空串 → 普通删字",
                BackspacePlanner.plan("", 0, "董思佟", ""), Kind.DELETE_TEXT_CHAR_END_COMPOSITION, null);
    }

    /** 组字中途才允许整体撤销：删掉中文，拼音回到缓冲区可继续编辑 */
    private static void testUndoDuringComposition() {
        System.out.println("[2] 组字中途仍可整体撤销已选词");

        Plan p = BackspacePlanner.plan("tong", 4, "董思佟", "dongsitong");
        expectKind("缓冲区还有拼音 + 有已选词 → 撤销整词", p, Kind.UNDO_COMMITTED_WORD, null);
        check("撤销后缓冲区 = 原拼音 + 剩余输入",
                "dongsitongtong".equals(p.restoredPinyin), "restoredPinyin=" + p.restoredPinyin);
        check("撤销时删除长度 = 已选词长度", p.committedChars == "董思佟".length(),
                "committedChars=" + p.committedChars);

        /* 逐字选词场景：dong 选「董」，缓冲区剩 sitong，回退要删 1 个字 */
        Plan single = BackspacePlanner.plan("sitong", 6, "董", "dong");
        expectKind("逐字选词也能撤销", single, Kind.UNDO_COMMITTED_WORD, null);
        check("逐字撤销缓冲区 = dongsitong", "dongsitong".equals(single.restoredPinyin),
                "restoredPinyin=" + single.restoredPinyin);
        check("逐字撤销只删 1 个字", single.committedChars == 1, "committedChars=" + single.committedChars);
    }

    /** 没有已选词时的两种删拼音行为，不能互相串味 */
    private static void testDeletePinyin() {
        System.out.println("[3] 单纯的删拼音");

        expectKind("光标在缓冲区末尾 → 删拼音字符",
                BackspacePlanner.plan("dong", 4, null, null), Kind.DELETE_PINYIN_CHAR, null);
        expectKind("光标在缓冲区中间 → 删拼音字符",
                BackspacePlanner.plan("dong", 2, null, null), Kind.DELETE_PINYIN_CHAR, null);

        Plan head = BackspacePlanner.plan("dong", 0, null, null);
        expectKind("光标已在最前面 → 删输入框字符", head, Kind.DELETE_TEXT_CHAR, null);
        check("删输入框字符时不动缓冲区", head.restoredPinyin == null && head.committedChars == 0, head.toString());
    }

    /** 串起整串操作，确认状态机不会把旧历史带进下一轮 */
    private static void testSequenceAfterCommitThenBackspace() {
        System.out.println("[4] 序列：选词上屏 → 回退 → 再回退");

        /* 模拟服务层：buffer + 已选词历史 */
        StringBuilder buffer = new StringBuilder();
        String lastWord = null;
        String lastPinyin = null;
        int cursor = 0;

        /* 1. 敲 dongsitong */
        if (buffer.length() == 0) lastWord = lastPinyin = null;   /* 新 composition，旧历史作废 */
        buffer.append("dongsitong");
        cursor = buffer.length();

        /* 2. 选中「董思佟」：记录历史，缓冲区清空（整串被消费） */
        lastWord = "董思佟";
        lastPinyin = "dongsitong";
        buffer.setLength(0);
        cursor = 0;

        /* 3. 第一次回退：必须是普通删字，且历史作废、缓冲区保持空 */
        Plan p1 = BackspacePlanner.plan(buffer, cursor, lastWord, lastPinyin);
        expectKind("上屏后第一次回退 = 普通删字", p1, Kind.DELETE_TEXT_CHAR_END_COMPOSITION, null);
        if (p1.kind == Kind.DELETE_TEXT_CHAR_END_COMPOSITION) {
            lastWord = null;
            lastPinyin = null;
        }
        check("回退后缓冲区仍为空", buffer.length() == 0, "buffer=" + buffer);
        check("回退后历史已作废", lastWord == null && lastPinyin == null,
                "lastWord=" + lastWord + ", lastPinyin=" + lastPinyin);

        /* 4. 第二次回退：还是普通删字，绝不能突然冒出候选栏 */
        Plan p2 = BackspacePlanner.plan(buffer, cursor, lastWord, lastPinyin);
        expectKind("第二次回退仍是普通删字", p2, Kind.DELETE_TEXT_CHAR_END_COMPOSITION, null);
    }

    /** 组字中途撤销后，缓冲区恢复的拼音要能继续被删、继续选词，而不是卡死 */
    private static void testUndoThenBackspaceAgain() {
        System.out.println("[5] 撤销后再删：回到普通删拼音");

        StringBuilder buffer = new StringBuilder("tong");
        int cursor = buffer.length();
        Plan p = BackspacePlanner.plan(buffer, cursor, "董思佟", "dongsitong");
        expectKind("先撤销整词", p, Kind.UNDO_COMMITTED_WORD, null);

        buffer.setLength(0);
        buffer.append(p.restoredPinyin);
        cursor = buffer.length();

        Plan again = BackspacePlanner.plan(buffer, cursor, null, null);
        expectKind("撤销后回退变成删拼音字符", again, Kind.DELETE_PINYIN_CHAR, null);
    }

    /* ---------------------------------------------------------------- */

    public static void main(String[] args) {
        System.out.println("BackspacePlanner 回归测试");
        System.out.println("--------------------------------------------------");
        testBackspaceAfterCommitIsPlainDelete();
        testUndoDuringComposition();
        testDeletePinyin();
        testSequenceAfterCommitThenBackspace();
        testUndoThenBackspaceAgain();
        System.out.println("--------------------------------------------------");
        if (failures.isEmpty()) {
            System.out.println("全部通过：" + passed + " 项");
            return;
        }
        System.out.println("通过 " + passed + " 项，失败 " + failures.size() + " 项：");
        for (String f : failures) System.out.println("  - " + f);
        System.exit(1);
    }
}

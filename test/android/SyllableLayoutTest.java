import com.dapeng.ime.SyllableLayout;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * 声韵双拼键位表回归测试（纯 JVM，不依赖 Android 模拟器、不需要 gradle）。
 *
 * <p>守住三件事：
 * <ul>
 *   <li>第一页 3 行各 11 键：23 个声母 + 10 个零声母韵母，不重不漏</li>
 *   <li>每个声母的韵母页非空、不重复，拼出的音节都是小写字母且总数为
 *       404 个（词典里真正能出单字的音节；数据来自 data/keys.bin 扫描）</li>
 *   <li>ü 的显示与内部输入值映射正确：键帽显示 ü / üe，送进引擎的是 v / ve</li>
 * </ul>
 *
 * <p>跑法：test/run_android_tests.sh（或 javac + java 本文件）。
 */
public final class SyllableLayoutTest {

    private static int passed = 0;
    private static final List<String> failures = new ArrayList<>();

    private static void check(String name, boolean ok, String detail) {
        if (ok) {
            passed++;
            System.out.println("  PASS  " + name);
        } else {
            failures.add(name + "  ←  " + detail);
            System.out.println("  FAIL  " + name + "  ←  " + detail);
        }
    }

    private static boolean contains(String[] arr, String v) {
        for (String s : arr) if (s.equals(v)) return true;
        return false;
    }

    private static void testFirstPageLayout() {
        System.out.println("[1] 第一页三行键位");
        check("第 1 行 11 键", SyllableLayout.ROW1.length == 11, "len=" + SyllableLayout.ROW1.length);
        check("第 2 行 11 键", SyllableLayout.ROW2.length == 11, "len=" + SyllableLayout.ROW2.length);
        check("第 3 行 11 键", SyllableLayout.ROW3.length == 11, "len=" + SyllableLayout.ROW3.length);

        Set<String> seen = new HashSet<>();
        List<String> initials = new ArrayList<>();
        List<String> zeroFinals = new ArrayList<>();
        for (String[] row : new String[][]{SyllableLayout.ROW1, SyllableLayout.ROW2, SyllableLayout.ROW3}) {
            for (String k : row) {
                check("键位不重复：" + k, seen.add(k), "重复出现");
                if (SyllableLayout.isInitial(k)) initials.add(k);
                else zeroFinals.add(k);
            }
        }
        check("声母 23 个", initials.size() == 23, "实际 " + initials.size());
        check("零声母韵母 10 个", zeroFinals.size() == 10, "实际 " + zeroFinals.size());
        check("ZERO_FINALS 与第三页零声母键一致",
                zeroFinals.size() == SyllableLayout.ZERO_FINALS.length
                        && zeroFinals.containsAll(java.util.Arrays.asList(SyllableLayout.ZERO_FINALS)),
                "zero=" + zeroFinals);
        check("INITIALS 表与键位一致",
                initials.size() == SyllableLayout.INITIALS.length
                        && initials.containsAll(java.util.Arrays.asList(SyllableLayout.INITIALS)),
                "initials=" + initials);
        for (String f : SyllableLayout.ZERO_FINALS) {
            check("零声母韵母不是声母：" + f, !SyllableLayout.isInitial(f), f + " 被当成声母");
        }
    }

    private static void testFinalTables() {
        System.out.println("[2] 声母 → 韵母页");
        check("未知声母返回空", SyllableLayout.finalsFor("xx").length == 0, "应为空");
        check("null 声母返回空", SyllableLayout.finalsFor(null).length == 0, "应为空");

        int total = 0;
        for (String ini : SyllableLayout.ROW1) total += checkInitial(ini);
        for (String ini : SyllableLayout.ROW2) total += checkInitial(ini);
        total += checkInitial("w");
        check("声母 + 韵母音节总数 394", total == 394, "实际 " + total);
        check("加上 10 个零声母音节共 404", total + SyllableLayout.ZERO_FINALS.length == 404,
                "实际 " + (total + SyllableLayout.ZERO_FINALS.length));
    }

    private static int checkInitial(String ini) {
        String[] finals = SyllableLayout.finalsFor(ini);
        check("声母 " + ini + " 有韵母", finals.length > 0, "为空");
        Set<String> seen = new HashSet<>();
        for (String f : finals) {
            check("声母 " + ini + " 韵母不重复：" + f, seen.add(f), "重复");
            String py = ini + f;
            check("音节 " + py + " 小写字母", py.matches("[a-z]+"), py);
            check("音节 " + py + " 长度合法", py.length() >= 1 && py.length() <= 6, py);
        }
        return finals.length;
    }

    private static void testSpotChecks() {
        System.out.println("[3] 典型可拼组合与防伪组合");
        check("b 可拼 16 个韵母", SyllableLayout.finalsFor("b").length == 16,
                "实际 " + SyllableLayout.finalsFor("b").length);
        check("l 可拼 25 个韵母", SyllableLayout.finalsFor("l").length == 25,
                "实际 " + SyllableLayout.finalsFor("l").length);
        check("w 可拼 9 个韵母", SyllableLayout.finalsFor("w").length == 9,
                "实际 " + SyllableLayout.finalsFor("w").length);

        check("b 可拼 a（ba）", contains(SyllableLayout.finalsFor("b"), "a"), "缺 a");
        check("b 不能拼 ua（bua 只是「不嗄」跨音节，不是单字音节）",
                !contains(SyllableLayout.finalsFor("b"), "ua"), "不应包含 ua");
        check("j 可拼 ü 系（u / ue / uan / un）",
                contains(SyllableLayout.finalsFor("j"), "u")
                        && contains(SyllableLayout.finalsFor("j"), "ue")
                        && contains(SyllableLayout.finalsFor("j"), "uan")
                        && contains(SyllableLayout.finalsFor("j"), "un"), "缺 ü 系");
        check("j 不拼 a", !contains(SyllableLayout.finalsFor("j"), "a"), "不应包含 a");
        check("n 有 v / ve（nü / nüe）",
                contains(SyllableLayout.finalsFor("n"), "v")
                        && contains(SyllableLayout.finalsFor("n"), "ve"), "缺 v/ve");
        check("l 有 v / ve / iang",
                contains(SyllableLayout.finalsFor("l"), "v")
                        && contains(SyllableLayout.finalsFor("l"), "ve")
                        && contains(SyllableLayout.finalsFor("l"), "iang"), "缺 l 韵母");
        check("y 有 o / ue / uan / un",
                contains(SyllableLayout.finalsFor("y"), "o")
                        && contains(SyllableLayout.finalsFor("y"), "ue")
                        && contains(SyllableLayout.finalsFor("y"), "uan")
                        && contains(SyllableLayout.finalsFor("y"), "un"), "缺 y 韵母");
        check("w 有 eng（weng）", contains(SyllableLayout.finalsFor("w"), "eng"), "缺 eng");
        check("zh 有 uang（zhuang）", contains(SyllableLayout.finalsFor("zh"), "uang"), "缺 uang");
        check("f 不拼 i / ai", !contains(SyllableLayout.finalsFor("f"), "i")
                && !contains(SyllableLayout.finalsFor("f"), "ai"), "f 不应含 i/ai");
    }

    private static void testLabels() {
        System.out.println("[4] ü 的显示与输入映射");
        check("v 键帽显示 ü", "ü".equals(SyllableLayout.label("v")), SyllableLayout.label("v"));
        check("ve 键帽显示 üe", "üe".equals(SyllableLayout.label("ve")), SyllableLayout.label("ve"));
        check("普通韵母原样显示", "ang".equals(SyllableLayout.label("ang")), SyllableLayout.label("ang"));
        check("u 原样显示（j/q/x/y 后写 u）", "u".equals(SyllableLayout.label("u")), SyllableLayout.label("u"));
    }

    public static void main(String[] args) {
        System.out.println("SyllableLayout 键位表测试");
        System.out.println("--------------------------------------------------");
        testFirstPageLayout();
        testFinalTables();
        testSpotChecks();
        testLabels();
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

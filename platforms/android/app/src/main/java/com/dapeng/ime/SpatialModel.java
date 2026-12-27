package com.dapeng.ime;

import android.view.View;

import java.util.Map;

/**
 * 空间键目标模型（公式版，无需训练数据，思路同 Gboard 的 spatial model）。
 *
 * 把每个按键的“手指落点分布”建模为二维高斯：
 * 中心 = 键中心，σx = 键宽 × FX，σy = 键高 × FY
 * （手指落点天然有散布；空格这类大键 σ 更大，天然更“容错”）。
 *
 * 贝叶斯公式给出某个触摸点属于各键的后验概率：
 *
 *     P(key | touch) ∝ prior(key) × exp( -½((dx/σx)² + (dy/σy)²) )
 *
 * 归一化后即“这次触摸想按这个键”的概率。救援路径（bestKey）先验取均匀分布
 * （键的大小差异已由高斯宽度体现）；边界纠偏（overrideKey）额外按键母频率加权，
 * 更接近 Gboard 的训练模型。
 *
 * 用法（见 KeyboardLayout.spatialRescue / spatialCorrect）分两层：
 * ① 几何命中落空时兜底（键缝、键盘边缘、滑出后抬起）——bestKey 救援；
 * ② 几何命中后再算一遍后验，手指明显偏向某字母邻键时纠正——overrideKey 纠偏。
 * 两者都只动"按偏/落空"的情形，直接按准的键不被改变，避免"明明按中的键被换掉"。
 *
 * 阈值经验值：两邻键中点处后验约 0.5/0.5（模糊，不救）；偏离中点
 * 30% 键宽处最优键后验约 0.65、对第二名比值约 2.2（救）。
 * iOS 侧 SpatialModel.swift 保持同一套公式与阈值。
 */
final class SpatialModel {

    /** 散布系数：σ 相对键宽/键高的比例。越大越宽容，也越容易跨键误救 */
    static final float FX = 0.40f;
    static final float FY = 0.55f;

    /** 救援阈值：后验概率至少要达到它、且至少是次优键的 REACH_MARGIN 倍，才敢救 */
    static final float REACH_MIN_PROB = 0.40f;
    static final float REACH_MARGIN = 1.5f;

    /**
     * 马氏距离上限：触摸点离键心超过 D_MAX 个 σ 就不参与救援。
     * 没有这道闸，大 σ 的键（空格）能从很远处把触摸“吸”过去——
     * 点键盘最下沿的空白会莫名上个空格。1.6σ ≈ 键外 60% 键宽处，
     * 正常按偏/键缝误触都在闸内，远距吸附被挡掉。
     */
    static final float D_MAX = 1.6f;
    private static final float D_MAX_SQ = D_MAX * D_MAX;

    /**
     * 边界纠偏阈值：几何命中后再算一遍后验，最优邻键的后验要达到命中键的
     * OVERRIDE_MARGIN 倍才纠正。几何似然对命中键恒占优（非重叠键内任一点都
     * 离命中键键心更近），所以纠偏只能靠字频先验在键缝附近把天平压过去——
     * 阈值越高越保守（越不容易"抢键"），越低越积极。1.8 是折中起点，可回调。
     */
    static final float OVERRIDE_MARGIN = 1.8f;

    /**
     * 26 字母在拼音输入中的相对频率（a..z）。由 data/lexicon.txt 95 万词条
     * 按词权重加权统计导出（i/n/a/u/g/h 最高，v/p/k/r 最低），作贝叶斯先验。
     * 仅用于边界纠偏（字母↔字母）；救援路径 bestKey 仍用均匀先验，避免动阈值。
     */
    private static final float[] LETTER_FREQ = {
            0.1110f, 0.0154f, 0.0164f, 0.0224f, 0.0562f, 0.0120f, 0.0708f,
            0.0693f, 0.1364f, 0.0243f, 0.0074f, 0.0201f, 0.0116f, 0.1244f,
            0.0568f, 0.0058f, 0.0122f, 0.0075f, 0.0293f, 0.0126f, 0.0896f,
            0.0013f, 0.0108f, 0.0207f, 0.0265f, 0.0293f
    };

    private SpatialModel() {}

    /**
     * 返回触摸点（屏幕坐标）最可能想按的键视图；置信度不够返回 null。
     * 坐标系统与 KeyboardLayout.hitTest 一致（getLocationOnScreen），
     * 两者结果可直接互为兜底。
     */
    static View bestKey(Map<View, ?> keyActions, float x, float y) {
        int n = keyActions.size();
        if (n == 0) return null;
        View[] views = new View[n];
        float[] logPost = new float[n];
        int m = 0;
        int[] loc = new int[2];
        for (View v : keyActions.keySet()) {
            if (!v.isShown()) continue;
            int w = v.getWidth(), h = v.getHeight();
            if (w <= 0 || h <= 0) continue;
            v.getLocationOnScreen(loc);
            double sx = w * FX, sy = h * FY;
            double dx = x - (loc[0] + w / 2.0);
            double dy = y - (loc[1] + h / 2.0);
            double d2 = (dx * dx) / (sx * sx) + (dy * dy) / (sy * sy);
            if (d2 > D_MAX_SQ) continue;   /* 离得太远，不参与救援 */
            logPost[m] = (float) (-0.5 * d2);
            views[m] = v;
            m++;
        }
        if (m == 0) return null;

        int best = 0;
        double max = logPost[0];
        for (int i = 1; i < m; i++) {
            if (logPost[i] > max) {
                max = logPost[i];
                best = i;
            }
        }
        /* 归一化比较在 log 域完成（最优键的 exp 项恒为 1，省去逐键求 exp）：
           P(best) = 1/Σ ≥ REACH_MIN_PROB  ⇔  Σ ≤ 1/REACH_MIN_PROB；
           P(best)/P(second) ≥ REACH_MARGIN  ⇔  -logDiff ≥ ln(REACH_MARGIN) */
        double sum = 0;
        double second = Double.NEGATIVE_INFINITY;
        for (int i = 0; i < m; i++) {
            double d = logPost[i] - max;
            sum += Math.exp(d);
            if (i != best && d > second) second = d;
        }
        if (sum > 1.0 / REACH_MIN_PROB) return null;
        if (second != Double.NEGATIVE_INFINITY
                && -second < Math.log(REACH_MARGIN)) return null;
        return views[best];
    }

    /** 取出按键代表的字母（a-z）；空格/退格/符号等非字母键返回 0 */
    private static char charOf(View v) {
        if (v instanceof android.widget.TextView) {
            CharSequence cs = ((android.widget.TextView) v).getText();
            if (cs != null && cs.length() == 1) {
                char c = Character.toLowerCase(cs.charAt(0));
                if (c >= 'a' && c <= 'z') return c;
            }
        }
        return 0;
    }

    /**
     * 边界纠偏：几何命中 hitKey 后再算一遍带字频先验的后验，若某个字母邻键的
     * 后验明显压过命中键（达到 OVERRIDE_MARGIN 倍），说明手指其实更偏向那个键，
     * 纠正过去；否则原样返回 hitKey。
     *
     * 只做字母↔字母：命中键不是字母就不纠；纠偏目标也只在字母键里选。空格、
     * 退格、符号永不参与——退格被"救"成字母会误上屏、字母被"救"成退格会误删，
     * 与 bestKey「退格永不救援」同一原则。几何似然对命中键恒占优，真正触发纠偏
     * 的是键缝附近字频先验的翻转，所以这是一层保守的兜底，不会大面积改键。
     */
    static View overrideKey(Map<View, ?> keyActions, View hitKey, float x, float y) {
        char hitCh = charOf(hitKey);
        if (hitCh == 0) return hitKey;   /* 命中键非字母，不纠 */

        int[] loc = new int[2];
        double hitLog = Double.NEGATIVE_INFINITY;
        double bestLog = Double.NEGATIVE_INFINITY;
        View best = null;
        for (View v : keyActions.keySet()) {
            if (!v.isShown()) continue;
            char ch = charOf(v);
            if (ch == 0) continue;       /* 只在字母键之间比较 */
            int w = v.getWidth(), h = v.getHeight();
            if (w <= 0 || h <= 0) continue;
            v.getLocationOnScreen(loc);
            double sx = w * FX, sy = h * FY;
            double dx = x - (loc[0] + w / 2.0);
            double dy = y - (loc[1] + h / 2.0);
            double d2 = (dx * dx) / (sx * sx) + (dy * dy) / (sy * sy);
            if (d2 > D_MAX_SQ) continue;
            double logPost = -0.5 * d2 + Math.log(LETTER_FREQ[ch - 'a']);
            if (v == hitKey) {
                hitLog = logPost;
            } else if (logPost > bestLog) {
                bestLog = logPost;
                best = v;
            }
        }
        /* 命中键太远（超 D_MAX 没进比较）或没有更优字母键，都不纠 */
        if (best == null || hitLog == Double.NEGATIVE_INFINITY) return hitKey;
        if (bestLog - hitLog >= Math.log(OVERRIDE_MARGIN)) return best;
        return hitKey;
    }
}
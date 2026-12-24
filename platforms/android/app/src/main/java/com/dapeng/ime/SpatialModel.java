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
 * 归一化后即“这次触摸想按这个键”的概率。先验目前取均匀分布
 * （键的大小差异已由高斯宽度体现）；将来可按键母频率加权，
 * 更接近 Gboard 的训练模型。
 *
 * 用法（见 KeyboardLayout.spatialRescue）：只在几何命中测试落空时
 * 兜底（键间缝隙、键盘边缘、滑出后抬起），绝不改变直接命中键的
 * 结果，避免“明明按中的键被换掉”的意外感。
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
}
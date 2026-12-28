import UIKit

/// 空间键目标模型（公式版，无需训练数据，思路同 Gboard 的 spatial model）。
///
/// 把每个按键的“手指落点分布”建模为二维高斯：
/// 中心 = 键中心，σx = 键宽 × fx，σy = 键高 × fy
/// （手指落点天然有散布；空格这类大键 σ 更大，天然更“容错”）。
///
/// 贝叶斯公式给出某个触摸点属于各键的后验概率：
///
///     P(key | touch) ∝ prior(key) × exp( -½((dx/σx)² + (dy/σy)²) )
///
/// 归一化后即“这次触摸想按这个键”的概率。先验目前取均匀分布
/// （键的大小差异已由高斯宽度体现）；将来可按键母频率加权，
/// 更接近 Gboard 的训练模型。
///
/// 用法（见 KeyboardViewController.handleGapTouch）：只在触摸落在
/// 键缝里（没命中任何按钮）时兜底，绝不干扰按钮的正常命中。
/// 公式与阈值同 Android 侧 SpatialModel.java 保持一致。
enum SpatialModel {

    /// 散布系数：σ 相对键宽/键高的比例。越大越宽容，也越容易跨键误救
    static let fx: CGFloat = 0.40
    static let fy: CGFloat = 0.55

    /// 救援阈值：后验概率至少要达到它、且至少是次优键的 reachMargin 倍，才敢救
    static let reachMinProb: CGFloat = 0.40
    static let reachMargin: CGFloat = 1.5

    /// 马氏距离上限：触摸点离键心超过 dMax 个 σ 就不参与救援。
    /// 没有这道闸，大 σ 的键（空格）能从很远处把触摸“吸”过去——
    /// 点键盘最下沿的空白会莫名上个空格。1.6σ ≈ 键外 60% 键宽处，
    /// 正常按偏/键缝误触都在闸内，远距吸附被挡掉。
    static let dMax: CGFloat = 1.6
    private static let dMaxSq: CGFloat = dMax * dMax

    /// 参与计算的键：查询坐标系里的键框 + 按钮对象（用于触发与高亮反馈）
    struct Target {
        let frame: CGRect
        let object: AnyObject
    }

    /// 返回触摸点最可能想按的键；置信度不够返回 nil。
    /// 阈值比较在 log 域完成（最优键的 exp 项恒为 1）：
    /// P(best) = 1/Σ ≥ reachMinProb ⇔ Σ ≤ 1/reachMinProb；
    /// P(best)/P(second) ≥ reachMargin ⇔ -logDiff ≥ ln(reachMargin)。
    static func bestTarget(_ targets: [Target], at point: CGPoint) -> Target? {
        guard !targets.isEmpty else { return nil }
        var lps: [CGFloat] = []
        var valid: [Target] = []
        lps.reserveCapacity(targets.count)
        valid.reserveCapacity(targets.count)
        for t in targets {
            let sx = t.frame.width * fx, sy = t.frame.height * fy
            guard sx > 0, sy > 0 else { continue }
            let dx = point.x - t.frame.midX
            let dy = point.y - t.frame.midY
            let d2 = (dx * dx) / (sx * sx) + (dy * dy) / (sy * sy)
            guard d2 <= dMaxSq else { continue }   /* 离得太远，不参与救援 */
            lps.append(-0.5 * d2)
            valid.append(t)
        }
        guard !lps.isEmpty else { return nil }

        var best = 0
        var max = lps[0]
        for i in 1..<lps.count where lps[i] > max {
            max = lps[i]
            best = i
        }

        var sum: CGFloat = 0
        var second: CGFloat = -.infinity
        for i in 0..<lps.count {
            let d = lps[i] - max
            sum += exp(d)
            if i != best, d > second { second = d }
        }
        guard sum <= 1 / reachMinProb else { return nil }
        if second != -.infinity, -second < log(reachMargin) { return nil }
        return valid[best]
    }
}

/// 能“捞缝隙”的行容器：触摸落在键缝里（没命中任何按钮）时，
/// 不再像现在这样静默丢弃，而是把抬手指坐标交给空间模型兜底判定。
/// 按钮是 UIControl，命中测试时优先于容器，正常按键完全不受影响；
/// 从按钮上开始的触摸也始终归按钮跟踪，不会走到这里。
final class GapCatchStackView: UIStackView {

    /// 缝隙处抬手时的回调，参数为抬手指在本视图坐标系里的位置
    var onGapTouchEnd: ((CGPoint) -> Void)?

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        super.touchesEnded(touches, with: event)
        guard let touch = touches.first else { return }
        onGapTouchEnd?(touch.location(in: self))
    }
}
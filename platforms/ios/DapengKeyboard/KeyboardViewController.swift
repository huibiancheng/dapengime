import UIKit

/// 键盘按键动作。标题只是显示，行为由这里决定。
private enum KeyAction {
    case character(String)   // 字母：中文模式进拼音缓冲，英文模式直接上屏
    case raw(String)         // 数字 / 符号：直接上屏（中文模式映射成全角）
    case shift
    case delete
    case page(KeyboardPage)
    case language
    case space
    case ret
}

/// 键盘页：字母 / 符号 / 数字，与 Android 键盘一一对应
private enum KeyboardPage {
    case letters
    case symbols
    case numbers
}

private enum KeyStyle {
    case normal      // 白底
    case function    // 浅灰底
    case accent      // 蓝底白字
}

/// 一个按键的完整描述
private struct KeySpec {
    let title: String
    let action: KeyAction
    var hint: String? = nil          // 键帽左上角小字（长按输入）
    var weight: CGFloat = 1
    var style: KeyStyle = .normal
    var fontSize: CGFloat = 20
}

private final class KeyButton: UIButton {
    var action: KeyAction = .raw("")
    var hint: String?
    private let hintLabel = UILabel()

    /// 键帽左上角的小字（数字 / 符号角标）
    func setHint(_ text: String?) {
        hint = text
        guard let text = text, !text.isEmpty else {
            hintLabel.removeFromSuperview()
            return
        }
        hintLabel.text = text
        hintLabel.font = .systemFont(ofSize: 11)
        hintLabel.textColor = UIColor(white: 0.43, alpha: 1)
        hintLabel.isUserInteractionEnabled = false
        hintLabel.translatesAutoresizingMaskIntoConstraints = false
        if hintLabel.superview == nil {
            addSubview(hintLabel)
            NSLayoutConstraint.activate([
                hintLabel.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 6),
                hintLabel.topAnchor.constraint(equalTo: topAnchor, constant: 2),
            ])
        }
    }
}

/// 大鹏输入法 iOS 键盘：布局与 Android 对齐，输入逻辑全部走 DapengEngine。
final class KeyboardViewController: UIInputViewController {

    // MARK: - 引擎

    private let engine = DapengEngine.sharedEngine()
    private var engineReady = false
    private var enginePrepared = false

    // MARK: - 输入状态

    private var buffer = ""
    private var candidates: [DapengCandidate] = []
    private var emojiMode = false
    private var englishMode = false
    private var shifted = false
    private var kbPage: KeyboardPage = .letters

    private let maxCandidates = 64

    // MARK: - 视图

    private let candidateScroll = UIScrollView()
    private let candidateStack = UIStackView()
    private let rowsStack = GapCatchStackView()
    private var heightConstraint: NSLayoutConstraint?

    // MARK: - 键位表（与 Android KeyboardLayout 一致）

    private static let row1Letters = ["q", "w", "e", "r", "t", "y", "u", "i", "o", "p"]
    private static let row1Hints = ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0"]
    private static let row2Letters = ["a", "s", "d", "f", "g", "h", "j", "k", "l"]
    private static let row2Hints = ["~", "@", "#", "!", "%", "&", "*", "(", ")"]
    private static let row3Letters = ["z", "x", "c", "v", "b", "n", "m"]
    private static let row3Hints = ["`", "/", "-", "=", ":", ";", "?"]

    private static let symRow2CN = ["@", "#", "￥", "%", "&", "*", "（", "）", "-", "+"]
    private static let symRow2EN = ["@", "#", "￥", "%", "&", "*", "(", ")", "-", "+"]
    private static let symRow3CN = ["、", "。", "，", "？", "！", "：", "；", "“", "”", "‘"]
    private static let symRow3EN = [",", ".", "?", "!", ":", ";", "\"", "'", "/", "~"]

    /// 中文模式下直接输出全角标点
    private let fullwidthPunctuation: [String: String] = [
        ",": "，", ".": "。", ";": "；", ":": "：", "?": "？", "!": "！",
        "(": "（", ")": "）", "\"": "“", "'": "‘", "-": "－", "/": "／",
        "@": "＠", "¥": "￥", "“": "“",
    ]

    // MARK: - 生命周期

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemGray5
        setupLayout()
        rebuildKeys()
        renderCandidates()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        prepareEngineIfNeeded()
        // 每次唤起键盘都从干净状态开始，避免上次残留的拼音 buffer
        buffer = ""
        candidates = []
        kbPage = .letters
        emojiMode = false
        renderCandidates()
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        engine.breakContext()
    }

    override func viewWillLayoutSubviews() {
        super.viewWillLayoutSubviews()
        // 与 Android 一致：四行按键 + 候选条，竖屏约 306pt、横屏 262pt
        let target: CGFloat = view.bounds.width > view.bounds.height ? 262 : 306
        if let constraint = heightConstraint, constraint.constant != target {
            constraint.constant = target
        }
    }

    // MARK: - 引擎初始化

    private func prepareEngineIfNeeded() {
        guard !enginePrepared else { return }
        enginePrepared = true

        let fm = FileManager.default
        let groupDir = fm.containerURL(
            forSecurityApplicationGroupIdentifier: "group.org.dapeng.inputmethod")
        let baseDir = groupDir?.appendingPathComponent("Library/Application Support",
                                                       isDirectory: true)
            ?? fm.urls(for: .documentDirectory, in: .userDomainMask).first
        let userFile = baseDir?.appendingPathComponent("user-ios.txt")
        if let dir = baseDir {
            try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }
        guard let resources = Bundle.main.resourcePath else { return }
        engineReady = engine.open(withResourceDirectory: resources,
                                  userDictionaryPath: userFile?.path)
        if !engineReady {
            NSLog("[dapeng] 核心引擎初始化失败，请检查扩展 bundle 里的 Data/ 目录")
        }
    }

    // MARK: - 布局

    private func setupLayout() {
        candidateStack.axis = .horizontal
        candidateStack.spacing = 2
        candidateStack.alignment = .center
        candidateStack.translatesAutoresizingMaskIntoConstraints = false
        candidateScroll.showsHorizontalScrollIndicator = false
        candidateScroll.alwaysBounceHorizontal = true
        candidateScroll.addSubview(candidateStack)
        NSLayoutConstraint.activate([
            candidateStack.leadingAnchor.constraint(
                equalTo: candidateScroll.contentLayoutGuide.leadingAnchor),
            candidateStack.trailingAnchor.constraint(
                equalTo: candidateScroll.contentLayoutGuide.trailingAnchor),
            candidateStack.topAnchor.constraint(
                equalTo: candidateScroll.contentLayoutGuide.topAnchor),
            candidateStack.bottomAnchor.constraint(
                equalTo: candidateScroll.contentLayoutGuide.bottomAnchor),
            candidateStack.heightAnchor.constraint(
                equalTo: candidateScroll.frameLayoutGuide.heightAnchor),
        ])

        // iOS 必须保留"切换输入法"入口，表情入口也放这里，不占用按键区
        let settings = UIStackView(arrangedSubviews: [
            makeBarButton("🌐", #selector(tapGlobe)),
            makeBarButton("😊", #selector(tapEmoji)),
        ])
        settings.axis = .horizontal
        settings.spacing = 2

        let bar = UIStackView(arrangedSubviews: [candidateScroll, settings])
        bar.axis = .horizontal
        bar.spacing = 2
        bar.alignment = .fill
        bar.heightAnchor.constraint(equalToConstant: 42).isActive = true

        rowsStack.axis = .vertical
        rowsStack.spacing = 6
        rowsStack.distribution = .fillEqually
        setupGapCatch(rowsStack)

        let root = UIStackView(arrangedSubviews: [bar, rowsStack])
        root.axis = .vertical
        root.spacing = 6
        root.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(root)
        NSLayoutConstraint.activate([
            root.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 4),
            root.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -4),
            root.topAnchor.constraint(equalTo: view.topAnchor, constant: 6),
            root.bottomAnchor.constraint(lessThanOrEqualTo: view.bottomAnchor, constant: -4),
        ])

        let height = view.heightAnchor.constraint(equalToConstant: 306)
        height.priority = UILayoutPriority(999)
        height.isActive = true
        heightConstraint = height
    }

    private func makeBarButton(_ title: String, _ action: Selector) -> UIButton {
        let button = UIButton(type: .system)
        button.setTitle(title, for: .normal)
        button.titleLabel?.font = .systemFont(ofSize: 17)
        button.widthAnchor.constraint(equalToConstant: 32).isActive = true
        button.addTarget(self, action: action, for: .touchUpInside)
        return button
    }

    private func rebuildKeys() {
        rowsStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        switch kbPage {
        case .letters: rowsStack.addArrangedSubview(makeRow(letterSpecs()))
        case .symbols: rowsStack.addArrangedSubview(makeRow(symbolSpecs()))
        case .numbers: rowsStack.addArrangedSubview(makeRow(numberSpecs()))
        }
    }

    // MARK: - 各页键位（与 Android 同构）

    /// 字母页：Q-P 带数字角标、A-L 带符号角标、Z-M 与 Shift/退格，底行 符/123/，/空格/。/中英/↵
    private func letterSpecs() -> [KeySpec] {
        var specs: [KeySpec] = []
        for (letter, hint) in zip(Self.row1Letters, Self.row1Hints) {
            let shown = shifted ? letter.uppercased() : letter
            specs.append(KeySpec(title: shown, action: .character(letter),
                                 hint: hint, fontSize: 22))
        }
        for (letter, hint) in zip(Self.row2Letters, Self.row2Hints) {
            let shown = shifted ? letter.uppercased() : letter
            specs.append(KeySpec(title: shown, action: .character(letter),
                                 hint: hint, fontSize: 22))
        }
        specs.append(KeySpec(title: shifted ? "⇪" : "⇧", action: .shift,
                             weight: 1.2, style: .function))
        for (letter, hint) in zip(Self.row3Letters, Self.row3Hints) {
            let shown = shifted ? letter.uppercased() : letter
            specs.append(KeySpec(title: shown, action: .character(letter),
                                 hint: hint, fontSize: 22))
        }
        specs.append(KeySpec(title: "⌫", action: .delete, weight: 1.2, style: .function))

        let punct = englishMode ? [",", "."] : ["，", "。"]
        specs.append(KeySpec(title: "符", action: .page(.symbols),
                             style: .function, fontSize: 16))
        specs.append(KeySpec(title: "123", action: .page(.numbers),
                             style: .function, fontSize: 16))
        specs.append(KeySpec(title: punct[0], action: .raw(punct[0])))
        specs.append(KeySpec(title: "空格", action: .space, weight: 3, fontSize: 16))
        specs.append(KeySpec(title: punct[1], action: .raw(punct[1])))
        specs.append(KeySpec(title: "中/英", action: .language,
                             style: .function, fontSize: 14))
        specs.append(KeySpec(title: "↵", action: .ret, weight: 2, style: .accent))
        return specs
    }

    /// 符号页：数字行 + 两行符号 + ABC/空格/⌫/↵
    private func symbolSpecs() -> [KeySpec] {
        var specs: [KeySpec] = (0...9).map {
            KeySpec(title: "\($0)", action: .raw("\($0)"))
        }
        for sym in (englishMode ? Self.symRow2EN : Self.symRow2CN) {
            specs.append(KeySpec(title: sym, action: .raw(sym)))
        }
        for sym in (englishMode ? Self.symRow3EN : Self.symRow3CN) {
            specs.append(KeySpec(title: sym, action: .raw(sym)))
        }
        specs.append(KeySpec(title: "ABC", action: .page(.letters),
                             weight: 1.5, style: .function, fontSize: 16))
        specs.append(KeySpec(title: "空格", action: .space, weight: 4, fontSize: 16))
        specs.append(KeySpec(title: "⌫", action: .delete, weight: 1.5, style: .function))
        specs.append(KeySpec(title: "↵", action: .ret, weight: 3, style: .accent))
        return specs
    }

    /// 数字页：左侧运算符 + 3×3 数字 + 符/返回/0/空格/↵
    private func numberSpecs() -> [KeySpec] {
        let ops = ["+", "-", "*"]
        let grid = [["1", "2", "3"], ["4", "5", "6"], ["7", "8", "9"]]
        var specs: [KeySpec] = []
        for (i, op) in ops.enumerated() {
            specs.append(KeySpec(title: op, action: .raw(op), style: .function))
            for digit in grid[i] {
                specs.append(KeySpec(title: digit, action: .raw(digit)))
            }
            let right = ["⌫", ".", "/"][i]
            if right == "⌫" {
                specs.append(KeySpec(title: right, action: .delete, style: .function))
            } else {
                specs.append(KeySpec(title: right, action: .raw(right), style: .function))
            }
        }
        specs.append(KeySpec(title: "符", action: .page(.symbols),
                             style: .function, fontSize: 16))
        specs.append(KeySpec(title: "返回", action: .page(.letters),
                             style: .function, fontSize: 16))
        specs.append(KeySpec(title: "0", action: .raw("0")))
        specs.append(KeySpec(title: "空格", action: .space, weight: 2, fontSize: 16))
        specs.append(KeySpec(title: "↵", action: .ret, style: .accent))
        return specs
    }

    // MARK: - 键的构建

    private func makeRow(_ specs: [KeySpec]) -> UIStackView {
        let row = GapCatchStackView()
        row.axis = .horizontal
        row.spacing = 4
        row.distribution = .fill
        setupGapCatch(row)
        let total = specs.reduce(0) { $0 + $1.weight }
        for spec in specs {
            let key = KeyButton()
            configure(key, spec: spec)
            attach(key)
            row.addArrangedSubview(key)
            let width = key.widthAnchor.constraint(equalTo: row.widthAnchor,
                                                   multiplier: spec.weight / total)
            width.priority = UILayoutPriority(999)
            width.isActive = true
        }
        return row
    }

    private func configure(_ button: KeyButton, spec: KeySpec) {
        button.setTitle(spec.title, for: .normal)
        button.setTitleColor(spec.style == .accent ? .white : .label, for: .normal)
        button.titleLabel?.font = .systemFont(ofSize: spec.fontSize)
        switch spec.style {
        case .normal: button.backgroundColor = .systemBackground
        case .function: button.backgroundColor = .systemGray4
        case .accent: button.backgroundColor = .systemBlue
        }
        button.layer.cornerRadius = 8
        button.action = spec.action

        // 长按角标：与 Android 一致，键帽小字用长按输入
        button.setHint(spec.hint)
        if spec.hint != nil {
            let press = UILongPressGestureRecognizer(
                target: self, action: #selector(handleHint(_:)))
            press.minimumPressDuration = 0.35
            button.addGestureRecognizer(press)
        }
    }

    private func attach(_ button: KeyButton) {
        button.addAction(UIAction { [weak self, weak button] _ in
            guard let self = self, let button = button else { return }
            self.handle(button.action)
        }, for: .touchUpInside)
    }

    // MARK: - 空间模型救援（键缝兜底）

    /// 给行容器（rowsStack 与每一行）接上空间模型救援回调：
    /// 手指在键缝里抬起时，把坐标换算到 rowsStack 坐标系交给 handleGapTouch。
    private func setupGapCatch(_ stack: GapCatchStackView) {
        stack.onGapTouchEnd = { [weak self, weak stack] p in
            guard let self = self, let stack = stack else { return }
            self.handleGapTouch(stack.convert(p, to: self.rowsStack))
        }
    }

    /// 触摸落在键缝里抬起：用高斯空间模型算各键后验概率，
    /// 置信够就触发该键并给短暂高亮反馈。阈值在 SpatialModel 里定；
    /// 置信不够就保持沉默（与现状一致，缝隙仍是死区，不会误触）。
    private func handleGapTouch(_ p: CGPoint) {
        guard !rowsStack.arrangedSubviews.isEmpty else { return }
        var targets: [SpatialModel.Target] = []
        for row in rowsStack.arrangedSubviews {
            for sub in row.arrangedSubviews {
                guard let button = sub as? KeyButton else { continue }
                targets.append(SpatialModel.Target(
                    frame: row.convert(button.frame, to: rowsStack),
                    object: button))
            }
        }
        guard let hit = SpatialModel.bestTarget(targets, at: p),
              let button = hit.object as? KeyButton else { return }
        /* 短暂高亮，让用户知道是哪个键被“捞”起来了 */
        button.isHighlighted = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.12) { [weak button] in
            button?.isHighlighted = false
        }
        handle(button.action)
    }

    @objc private func handleHint(_ gesture: UILongPressGestureRecognizer) {
        guard gesture.state == .began,
              let button = gesture.view as? KeyButton,
              let hint = button.hint else { return }
        insertRaw(hint)
    }

    @objc private func tapGlobe() {
        advanceToNextInputMode()
    }

    @objc private func tapEmoji() {
        toggleEmoji()
    }

    // MARK: - 按键行为

    private func handle(_ action: KeyAction) {
        switch action {
        case .character(let text):
            handleCharacter(text)
        case .raw(let text):
            insertRaw(text)
        case .shift:
            shifted.toggle()
            rebuildKeys()
        case .delete:
            handleDelete()
        case .page(let target):
            kbPage = target
            rebuildKeys()
        case .language:
            toggleLanguage()
        case .space:
            handleSpace()
        case .ret:
            handleReturn()
        }
    }

    /// 数字 / 符号直接上屏；中文模式下映射成全角标点
    private func insertRaw(_ text: String) {
        if !buffer.isEmpty { commitFirstCandidateOrRaw() }
        if !englishMode && !emojiMode {
            textDocumentProxy.insertText(fullwidthPunctuation[text] ?? text)
        } else {
            textDocumentProxy.insertText(text)
        }
        clearShift()
    }

    private func handleCharacter(_ text: String) {
        if englishMode {
            textDocumentProxy.insertText(shifted ? text.uppercased() : text)
            clearShift()
            return
        }

        // 拼音 / 表情模式只接受小写字母
        let lower = text.lowercased()
        guard let scalar = lower.unicodeScalars.first,
              scalar.value >= 97, scalar.value <= 122 else {
            textDocumentProxy.insertText(text)
            clearShift()
            return
        }
        buffer.append(Character(String(scalar)))
        clearShift()
        refresh()
    }

    private func clearShift() {
        guard shifted else { return }
        shifted = false
        rebuildKeys()
    }

    private func handleDelete() {
        if !buffer.isEmpty {
            buffer.removeLast()
            refresh()
            return
        }
        if emojiMode {
            emojiMode = false
            refresh()
            return
        }
        textDocumentProxy.deleteBackward()
    }

    private func handleSpace() {
        if !candidates.isEmpty {
            commitCandidate(at: 0)
        } else if !buffer.isEmpty {
            commitRaw()
        } else {
            textDocumentProxy.insertText(" ")
        }
    }

    private func handleReturn() {
        if !buffer.isEmpty {
            commitRaw()
        } else {
            textDocumentProxy.insertText("\n")
        }
    }

    private func toggleLanguage() {
        englishMode.toggle()
        emojiMode = false
        resetComposition()
        rebuildKeys()
        refresh()
    }

    private func toggleEmoji() {
        emojiMode.toggle()
        englishMode = false
        resetComposition()
        refresh()
    }

    private func resetComposition() {
        buffer = ""
        candidates = []
        textDocumentProxy.unmarkText()
    }

    // MARK: - 候选

    private func refresh() {
        if engineReady && !englishMode {
            if emojiMode {
                candidates = engine.emojiCandidates(forQuery: buffer, maxResults: maxCandidates)
            } else if !buffer.isEmpty {
                candidates = engine.candidates(forPinyin: buffer, maxResults: maxCandidates)
            } else {
                candidates = []
            }
        } else {
            candidates = []
        }
        updateMarkedText()
        renderCandidates()
    }

    private func updateMarkedText() {
        guard !buffer.isEmpty else {
            textDocumentProxy.unmarkText()
            return
        }
        let text = emojiMode ? ":" + buffer : buffer
        textDocumentProxy.setMarkedText(text,
                                        selectedRange: NSRange(location: text.utf16.count,
                                                               length: 0))
    }

    private func renderCandidates() {
        candidateStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        candidateScroll.setContentOffset(.zero, animated: false)

        if candidates.isEmpty {
            // 与 Android 一致：没有候选时把正在输入的拼音显示在候选栏里
            if !buffer.isEmpty {
                let status = UILabel()
                status.text = emojiMode ? ":" + buffer : buffer
                status.font = .systemFont(ofSize: 17)
                status.textColor = .label
                status.setContentHuggingPriority(.required, for: .horizontal)
                candidateStack.addArrangedSubview(status)
            }
            return
        }

        for (index, candidate) in candidates.enumerated() {
            let font: UIFont = emojiMode
                ? .systemFont(ofSize: 22)
                : .systemFont(ofSize: 19)
            let button = makeCandidateButton(candidate.text, font: font) { [weak self] in
                self?.commitCandidate(at: index)
            }
            candidateStack.addArrangedSubview(button)
        }
    }

    private func makeCandidateButton(_ title: String, font: UIFont,
                                     action: @escaping () -> Void) -> UIButton {
        var configuration = UIButton.Configuration.plain()
        configuration.contentInsets = NSDirectionalEdgeInsets(
            top: 0, leading: 10, bottom: 0, trailing: 10)
        configuration.attributedTitle = AttributedString(
            title, attributes: AttributeContainer([.font: font]))
        let button = UIButton(configuration: configuration)
        button.addAction(UIAction { _ in action() }, for: .touchUpInside)
        return button
    }

    // MARK: - 上屏

    private func commitCandidate(at index: Int) {
        guard index >= 0, index < candidates.count else { return }
        let candidate = candidates[index]

        if !emojiMode && !englishMode && candidate.pinyinLength >= 0 && !buffer.isEmpty {
            if candidate.fromAbbrevSentence {
                /* 声母整句：走专用接口，按解出的词序列记 bigram */
                engine.learnAbbrevSentence(buffer, sentence: candidate.text)
            } else {
                let consume = min(candidate.pinyinLength, buffer.count)
                if consume > 0 {
                    engine.learn(pinyin: String(buffer.prefix(consume)), word: candidate.text)
                }
            }
        }

        textDocumentProxy.insertText(candidate.text)
        buffer = ""
        candidates = []
        emojiMode = false
        textDocumentProxy.unmarkText()
        renderCandidates()
    }

    private func commitRaw() {
        guard !buffer.isEmpty else { return }
        let text = buffer
        buffer = ""
        candidates = []
        emojiMode = false
        textDocumentProxy.insertText(text)
        textDocumentProxy.unmarkText()
        renderCandidates()
    }

    private func commitFirstCandidateOrRaw() {
        if !candidates.isEmpty {
            commitCandidate(at: 0)
        } else if !buffer.isEmpty {
            commitRaw()
        }
    }
}

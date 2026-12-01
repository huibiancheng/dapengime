import UIKit

/// 键盘按键动作。标题只是显示，行为由这里决定。
private enum KeyAction {
    case character(String)
    case shift
    case delete
    case symbols
    case globe
    case language
    case emoji
    case space
    case ret
}

private final class KeyButton: UIButton {
    var action: KeyAction = .character("")
}

/// 大鹏输入法 iOS 键盘：程序化 QWERTY + 候选条，输入逻辑全部走 DapengEngine。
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
    private var symbolsMode = false
    private var page = 0

    private let pageSize = 9
    private let maxCandidates = 45

    // MARK: - 视图

    private let previewLabel = UILabel()
    private let candidateScroll = UIScrollView()
    private let candidateStack = UIStackView()
    private let rowsStack = UIStackView()
    private let prevButton = UIButton(type: .system)
    private let nextButton = UIButton(type: .system)
    private var heightConstraint: NSLayoutConstraint?

    private let letterRows = [
        ["q", "w", "e", "r", "t", "y", "u", "i", "o", "p"],
        ["a", "s", "d", "f", "g", "h", "j", "k", "l"],
        ["shift", "z", "x", "c", "v", "b", "n", "m", "delete"],
    ]
    private let symbolRows = [
        ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0"],
        ["-", "/", ":", ";", "(", ")", "¥", "@", "“"],
        [".", ",", "?", "!", "'", "delete"],
    ]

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
        updatePreview()
        renderCandidates()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        prepareEngineIfNeeded()
        // 每次唤起键盘都从干净状态开始，避免上次残留的拼音 buffer
        buffer = ""
        candidates = []
        page = 0
        emojiMode = false
        updatePreview()
        renderCandidates()
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        engine.breakContext()
    }

    override func viewWillLayoutSubviews() {
        super.viewWillLayoutSubviews()
        let target: CGFloat = view.bounds.width > view.bounds.height ? 222 : 248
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
        previewLabel.font = .monospacedSystemFont(ofSize: 15, weight: .medium)
        previewLabel.textAlignment = .center
        previewLabel.adjustsFontSizeToFitWidth = true
        previewLabel.minimumScaleFactor = 0.6
        previewLabel.translatesAutoresizingMaskIntoConstraints = false
        previewLabel.widthAnchor.constraint(equalToConstant: 74).isActive = true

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

        prevButton.setTitle("‹", for: .normal)
        nextButton.setTitle("›", for: .normal)
        for button in [prevButton, nextButton] {
            button.titleLabel?.font = .systemFont(ofSize: 22)
            button.translatesAutoresizingMaskIntoConstraints = false
            button.widthAnchor.constraint(equalToConstant: 24).isActive = true
        }
        prevButton.addAction(UIAction { [weak self] _ in
            self?.turnPage(-1)
        }, for: .touchUpInside)
        nextButton.addAction(UIAction { [weak self] _ in
            self?.turnPage(1)
        }, for: .touchUpInside)

        let bar = UIStackView(arrangedSubviews: [
            previewLabel, candidateScroll, prevButton, nextButton,
        ])
        bar.axis = .horizontal
        bar.spacing = 2
        bar.alignment = .fill
        bar.heightAnchor.constraint(equalToConstant: 38).isActive = true

        rowsStack.axis = .vertical
        rowsStack.spacing = 6
        rowsStack.distribution = .fillEqually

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

        let height = view.heightAnchor.constraint(equalToConstant: 248)
        height.priority = UILayoutPriority(999)
        height.isActive = true
        heightConstraint = height
    }

    private func rebuildKeys() {
        rowsStack.arrangedSubviews.forEach { $0.removeFromSuperview() }

        for titles in symbolsMode ? symbolRows : letterRows {
            let row = UIStackView()
            row.axis = .horizontal
            row.spacing = 6
            row.distribution = .fillEqually
            row.heightAnchor.constraint(equalToConstant: 42).isActive = true
            for title in titles {
                row.addArrangedSubview(makeLetterKey(title))
            }
            rowsStack.addArrangedSubview(row)
        }
        rowsStack.addArrangedSubview(makeBottomRow())
    }

    private func makeLetterKey(_ title: String) -> KeyButton {
        let button = KeyButton()
        switch title {
        case "shift":
            configure(button, title: "⇧",
                      background: shifted ? .systemGray2 : .systemGray4)
            button.action = .shift
        case "delete":
            configure(button, title: "⌫", background: .systemGray4)
            button.action = .delete
        case "symbols":
            configure(button, title: symbolsMode ? "ABC" : "123",
                      background: .systemGray4, font: .systemFont(ofSize: 15))
            button.action = .symbols
        default:
            let shown = (!symbolsMode && shifted) ? title.uppercased() : title
            configure(button, title: shown, background: .systemBackground)
            button.action = .character(shown)
        }
        attach(button)
        return button
    }

    private func makeBottomRow() -> UIStackView {
        let row = UIStackView()
        row.axis = .horizontal
        row.spacing = 6
        row.distribution = .fill
        row.heightAnchor.constraint(equalToConstant: 42).isActive = true

        let emoji = KeyButton()
        configure(emoji, title: "😊", background: .systemGray4)
        emoji.action = .emoji

        let symbols = KeyButton()
        configure(symbols, title: symbolsMode ? "ABC" : "123",
                  background: .systemGray4, font: .systemFont(ofSize: 15))
        symbols.action = .symbols

        let globe = KeyButton()
        configure(globe, title: "🌐", background: .systemGray4)
        globe.action = .globe

        let language = KeyButton()
        configure(language, title: englishMode ? "英" : "中",
                  background: .systemGray4, font: .systemFont(ofSize: 15))
        language.action = .language

        let space = KeyButton()
        configure(space, title: "空格", background: .systemBackground,
                  font: .systemFont(ofSize: 16))
        space.action = .space

        let ret = KeyButton()
        configure(ret, title: "⏎", background: .systemBlue,
                  font: .systemFont(ofSize: 18))
        ret.setTitleColor(.white, for: .normal)
        ret.action = .ret

        let keys = [emoji, symbols, globe, language, space, ret]
        for key in keys {
            attach(key)
            row.addArrangedSubview(key)
        }
        for key in [emoji, symbols, globe, language, ret] {
            key.widthAnchor.constraint(equalTo: row.widthAnchor, multiplier: 0.1).isActive = true
        }
        return row
    }

    private func configure(_ button: UIButton, title: String, background: UIColor,
                           font: UIFont = .systemFont(ofSize: 20)) {
        button.setTitle(title, for: .normal)
        button.setTitleColor(.label, for: .normal)
        button.titleLabel?.font = font
        button.backgroundColor = background
        button.layer.cornerRadius = 5
        button.layer.shadowColor = UIColor.black.cgColor
        button.layer.shadowOpacity = 0.12
        button.layer.shadowOffset = CGSize(width: 0, height: 1)
        button.layer.shadowRadius = 0
    }

    private func attach(_ button: KeyButton) {
        button.addAction(UIAction { [weak self, weak button] _ in
            guard let self, let button else { return }
            self.handle(button.action)
        }, for: .touchUpInside)
    }

    // MARK: - 按键行为

    private func handle(_ action: KeyAction) {
        switch action {
        case .character(let text):
            handleCharacter(text)
        case .shift:
            shifted.toggle()
            rebuildKeys()
        case .delete:
            handleDelete()
        case .symbols:
            symbolsMode.toggle()
            rebuildKeys()
        case .globe:
            advanceToNextInputMode()
        case .language:
            toggleLanguage()
        case .emoji:
            toggleEmoji()
        case .space:
            handleSpace()
        case .ret:
            handleReturn()
        }
    }

    private func handleCharacter(_ text: String) {
        if symbolsMode {
            if !englishMode && !emojiMode {
                commitFirstCandidateOrRaw()
                textDocumentProxy.insertText(fullwidthPunctuation[text] ?? text)
            } else {
                textDocumentProxy.insertText(shifted ? text.uppercased() : text)
            }
            clearShift()
            return
        }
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
        page = 0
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
            page = 0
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
            commitCandidate(at: page * pageSize)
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
        page = 0
        textDocumentProxy.unmarkText()
    }

    // MARK: - 候选

    private var pageCount: Int {
        max(1, (candidates.count + pageSize - 1) / pageSize)
    }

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
        if page >= pageCount {
            page = max(0, pageCount - 1)
        }
        updateMarkedText()
        updatePreview()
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

    private func updatePreview() {
        if emojiMode {
            previewLabel.text = buffer.isEmpty ? "表情" : ":" + buffer
        } else if englishMode {
            previewLabel.text = "EN"
        } else if buffer.isEmpty {
            previewLabel.text = "中"
        } else {
            previewLabel.text = buffer
        }
    }

    private func renderCandidates() {
        candidateStack.arrangedSubviews.forEach { $0.removeFromSuperview() }

        let start = page * pageSize
        let end = min(candidates.count, start + pageSize)
        if start < end {
            for index in start..<end {
                let candidate = candidates[index]
                let font: UIFont = emojiMode
                    ? .systemFont(ofSize: 22)
                    : .systemFont(ofSize: 19)
                let button = makeCandidateButton(candidate.text, font: font) { [weak self] in
                    self?.commitCandidate(at: index)
                }
                candidateStack.addArrangedSubview(button)
            }
        }
        prevButton.isEnabled = page > 0
        nextButton.isEnabled = end < candidates.count
        candidateScroll.setContentOffset(.zero, animated: false)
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

    private func turnPage(_ delta: Int) {
        let target = page + delta
        guard target >= 0, target < pageCount else { return }
        page = target
        renderCandidates()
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
        page = 0
        emojiMode = false
        textDocumentProxy.unmarkText()
        updatePreview()
        renderCandidates()
    }

    private func commitRaw() {
        guard !buffer.isEmpty else { return }
        let text = buffer
        buffer = ""
        candidates = []
        page = 0
        emojiMode = false
        textDocumentProxy.insertText(text)
        textDocumentProxy.unmarkText()
        updatePreview()
        renderCandidates()
    }

    private func commitFirstCandidateOrRaw() {
        if !candidates.isEmpty {
            commitCandidate(at: page * pageSize)
        } else if !buffer.isEmpty {
            commitRaw()
        }
    }
}

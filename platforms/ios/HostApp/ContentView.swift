import SwiftUI

/// 宿主 App：只做启用引导和试打，输入逻辑全在键盘扩展里。
struct ContentView: View {
    @State private var text = ""

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("大鹏输入法 · iOS 键盘")
                .font(.title2)
                .bold()

            Text("""
            1. 打开 设置 → 通用 → 键盘 → 键盘 → 添加新键盘
            2. 选择「大鹏输入法」，不需要开启完全访问
            3. 在任意输入框里长按地球键切换到本键盘
            4. 中文输入：直接打拼音，空格上屏首选；点空白键切英文
            5. 表情：点 😊 后输入关键词，如 weixiao / meigui
            """)
                .font(.footnote)
                .foregroundColor(.secondary)

            TextEditor(text: $text)
                .frame(minHeight: 200)
                .padding(4)
                .overlay(
                    RoundedRectangle(cornerRadius: 8)
                        .stroke(Color.secondary.opacity(0.3))
                )
                .overlay(alignment: .topLeading) {
                    if text.isEmpty {
                        Text("在这里试打：nihao")
                            .foregroundColor(.secondary.opacity(0.6))
                            .padding(12)
                            .allowsHitTesting(false)
                    }
                }

            Button("打开键盘设置") {
                if let url = URL(string: UIApplication.openSettingsURLString) {
                    UIApplication.shared.open(url)
                }
            }
            .buttonStyle(.borderedProminent)

            Text("词库与用户词频只保存在本机；本键盘不联网。")
                .font(.caption)
                .foregroundColor(.secondary)

            Spacer()
        }
        .padding()
    }
}

/// 中性键名 ↔ 界面显示。
///
/// 配置文件里存的是名字（Minus / Equal / LeftBracket …），不是虚拟键码，
/// 这样同一份 config.json 在 Windows / Linux / macOS 上都能用，
/// 各平台接入层自己做 名字 → 本平台键码 的映射。
const Map<String, String> kKeyLabels = <String, String>{
  'Minus': '-',
  'Equal': '=',
  'LeftBracket': '[',
  'RightBracket': ']',
  'Comma': ',',
  'Period': '.',
  'Slash': '/',
  'Semicolon': ';',
  'Quote': "'",
  'Backslash': r'\',
  'PageUp': 'PageUp',
  'PageDown': 'PageDown',
  'LeftArrow': '←',
  'RightArrow': '→',
};

String keyLabel(String name) => kKeyLabels[name] ?? name;

/// 一组翻页键预设。上下翻页各若干个键名。
class PageKeyPreset {
  const PageKeyPreset({
    required this.id,
    required this.title,
    required this.prev,
    required this.next,
    required this.note,
  });

  final String id;
  final String title;
  final List<String> prev;
  final List<String> next;
  final String note;

  String get keysLabel {
    final String p = prev.map(keyLabel).join(' ');
    final String n = next.map(keyLabel).join(' ');
    return '$p / $n';
  }

  bool matches(List<String> actualPrev, List<String> actualNext) {
    if (prev.length != actualPrev.length || next.length != actualNext.length) {
      return false;
    }
    for (int i = 0; i < prev.length; i++) {
      if (prev[i] != actualPrev[i]) return false;
    }
    for (int i = 0; i < next.length; i++) {
      if (next[i] != actualNext[i]) return false;
    }
    return true;
  }
}

const List<PageKeyPreset> kPageKeyPresets = <PageKeyPreset>[
  PageKeyPreset(
    id: 'minus_equal',
    title: '减号 / 等号',
    prev: <String>['Minus'],
    next: <String>['Equal'],
    note: '默认，和主流拼音输入法一致',
  ),
  PageKeyPreset(
    id: 'brackets',
    title: '方括号',
    prev: <String>['LeftBracket'],
    next: <String>['RightBracket'],
    note: '经常要打减号时换成这个',
  ),
  PageKeyPreset(
    id: 'comma_period',
    title: '逗号 / 句号',
    prev: <String>['Comma'],
    next: <String>['Period'],
    note: '位置最顺手的两个键，代价是打英文标点时会被翻页吃掉',
  ),
  PageKeyPreset(
    id: 'arrows',
    title: '左右方向键',
    prev: <String>['LeftArrow'],
    next: <String>['RightArrow'],
    note: '不占用标点键，但会和文本光标移动抢键',
  ),
];

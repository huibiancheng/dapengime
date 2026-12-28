import 'package:material_ui/material_ui.dart';

/// 候选条预览：按当前"每页候选数"画出候选窗的样子，
/// 让"9 个"和"5 个"的差别一眼可见，不用切回输入法去试。
class CandidatePreview extends StatelessWidget {
  const CandidatePreview({super.key, required this.pageSize});

  final int pageSize;

  /// 用 qi 的高频字当样例
  static const List<String> _sample = <String>[
    '其', '起', '期', '气', '器', '七', '齐', '奇', '企',
  ];

  /// 假定总候选数 83（qi 的实际同音字数），用来算页码分母
  static const int _totalCandidates = 83;

  @override
  Widget build(BuildContext context) {
    final ColorScheme scheme = Theme.of(context).colorScheme;
    final List<String> items = _sample.take(pageSize).toList();
    final int pages = (_totalCandidates + pageSize - 1) ~/ pageSize;

    return Container(
      height: 46,
      decoration: BoxDecoration(
        color: scheme.surface,
        borderRadius: BorderRadius.circular(6),
        border: Border.all(color: scheme.outlineVariant),
      ),
      child: Row(
        children: <Widget>[
          const SizedBox(width: 6),
          for (int i = 0; i < items.length; i++)
            Expanded(child: _cell(context, i, items[i])),
          Container(width: 1, color: scheme.outlineVariant),
          Padding(
            padding: const EdgeInsets.symmetric(horizontal: 6),
            child: Row(
              mainAxisSize: MainAxisSize.min,
              children: <Widget>[
                Text(
                  '\u2039',
                  style: TextStyle(
                    fontSize: 15,
                    height: 1.0,
                    color: scheme.onSurfaceVariant,
                  ),
                ),
                const SizedBox(width: 3),
                Text(
                  '1/$pages',
                  style: TextStyle(
                    fontSize: 11,
                    color: scheme.onSurfaceVariant,
                  ),
                ),
                const SizedBox(width: 3),
                Text(
                  '\u203A',
                  style: TextStyle(
                    fontSize: 15,
                    height: 1.0,
                    color: scheme.onSurfaceVariant,
                  ),
                ),
              ],
            ),
          ),
        ],
      ),
    );
  }

  Widget _cell(BuildContext context, int index, String word) {
    final ColorScheme scheme = Theme.of(context).colorScheme;
    final bool selected = index == 0;

    return Container(
      margin: const EdgeInsets.symmetric(vertical: 5, horizontal: 1),
      decoration: selected
          ? BoxDecoration(
              color: scheme.primary.withValues(alpha: 0.14),
              borderRadius: BorderRadius.circular(4),
            )
          : null,
      child: Center(
        child: FittedBox(
          fit: BoxFit.scaleDown,
          child: Text.rich(
            TextSpan(
              children: <InlineSpan>[
                TextSpan(
                  text: '${index + 1}.',
                  style: TextStyle(
                    fontSize: 11,
                    color: scheme.onSurfaceVariant,
                  ),
                ),
                TextSpan(
                  text: word,
                  style: TextStyle(
                    fontSize: 15,
                    color: scheme.onSurface,
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

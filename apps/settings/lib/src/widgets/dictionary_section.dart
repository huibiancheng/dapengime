import 'dart:async';

import 'package:material_ui/material_ui.dart';

import '../dict_bridge.dart';
import '../dict_manifest.dart';
import 'section_card.dart';

/// 词库下载区：英文词库 + 专业词库（按后端返回的条目渲染），
/// 外加「清空用户词库」卡片。桌面端（[DesktopDictBackend]）与
/// 安卓端（[AndroidDictBackend]）共用这一套 UI，口径一致。
class DictionarySection extends StatefulWidget {
  const DictionarySection({
    super.key,
    required this.backend,
    this.showClearCard = true,
  });

  final DictBackend backend;

  /// 是否渲染「清空用户词库」卡片（两端都开）。
  final bool showClearCard;

  @override
  State<DictionarySection> createState() => _DictionarySectionState();
}

class _DictionarySectionState extends State<DictionarySection>
    with WidgetsBindingObserver {
  StreamSubscription<DictEvent>? _events;
  List<DictItemState> _items = const <DictItemState>[];
  bool _loading = true;
  String? _error;
  String? _dataDir;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _bootstrap();
    // 通道断开之类的流错误这里吞掉：状态可以重进页面再拉，不值得弹窗。
    _events = widget.backend.events().listen(_onEvent, onError: (_) {});
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _events?.cancel();
    super.dispose();
  }

  /// 回到前台重拉一遍状态：下载可能在后台完成（安卓侧尤其如此）。
  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) _bootstrap();
  }

  Future<void> _bootstrap() async {
    try {
      final List<DictItemState> items = await widget.backend.statuses();
      if (!mounted) return;
      setState(() {
        _items = items;
        _dataDir = widget.backend.dataDir;
        _loading = false;
      });
    } catch (error) {
      if (!mounted) return;
      setState(() {
        _error = '$error';
        _loading = false;
      });
    }
  }

  Future<void> _refreshStatuses() async {
    try {
      final List<DictItemState> items = await widget.backend.statuses();
      if (!mounted) return;
      setState(() {
        _items = items;
        _loading = false;
      });
    } catch (_) {
      // 刷不出来就算了，下次事件或重进页面再试
    }
  }

  void _onEvent(DictEvent event) {
    if (!mounted) return;
    if (event.phase == 'progress') {
      setState(() {
        _items = _items.map((DictItemState it) {
          if (it.entry.id != event.kind) return it;
          return it.copyWith(
            installed: false,
            bytes: event.done,
            downloading: true,
            done: event.done,
            total: event.total,
          );
        }).toList();
      });
    } else if (event.phase == 'ready') {
      _refreshStatuses();
      _toast(_readyMessage(event));
    } else if (event.phase == 'error') {
      _refreshStatuses();
      _toast('下载失败：${event.message ?? '未知原因'}');
    }
  }

  String _readyMessage(DictEvent event) {
    for (final DictItemState it in _items) {
      if (it.entry.id == event.kind) {
        return '${it.entry.name}已安装并启用，词就会进候选；'
            '不想要随时取消勾选';
      }
    }
    return '词库已安装';
  }

  /// 勾选/取消勾选词库：写启用清单（pro/enabled.txt），
  /// 引擎下一次查询即生效，不用重启。英文与专业词库同一套。
  Future<void> _toggleEnabled(DictEntry entry, bool value) async {
    try {
      await widget.backend.setEnabledDict(entry.id, value);
      await _refreshStatuses();
      if (!mounted) return;
      final String what = entry.role == 'english' ? '英文词' : '相关词';
      _toast(value
          ? '已启用${entry.name}，$what就会进候选'
          : '已停用${entry.name}，$what不再进候选');
    } catch (error) {
      if (!mounted) return;
      _toast('操作失败：$error');
      await _refreshStatuses();
    }
  }

  Future<void> _download(DictEntry entry) async {
    setState(() {
      _items = _items.map((DictItemState it) {
        if (it.entry.id != entry.id) return it;
        return it.copyWith(
          installed: false,
          bytes: 0,
          downloading: true,
          done: 0,
          total: 0,
        );
      }).toList();
    });
    try {
      await widget.backend.download(entry);
    } catch (error) {
      // download() 失败时已经推过 error 事件，这里只回滚 UI 状态
      if (!mounted) return;
      _refreshStatuses();
    }
  }

  Future<void> _remove(DictEntry entry) async {
    final String what =
        entry.role == 'english' ? '英文词' : '${entry.name}的词';
    final bool confirmed = await _confirm(
      title: '删除${entry.name}',
      message: '删除后$what不再进候选，中文输入不受影响；\n随时可以在这里重新下载。',
      confirmLabel: '删除',
    );
    if (!confirmed) return;
    try {
      await widget.backend.remove(entry);
      await _refreshStatuses();
      if (!mounted) return;
      _toast('已删除${entry.name}');
    } catch (error) {
      _toast('删除失败：$error');
    }
  }

  Future<void> _clearUserDict() async {
    final bool confirmed = await _confirm(
      title: '清空用户词库',
      message: '确定要删除所有学习到的词频和自定义词吗？\n'
          '下载的词库不受影响。清空后切回打字窗口即生效。',
      confirmLabel: '清空',
    );
    if (!confirmed) return;
    try {
      await widget.backend.clearUserDict();
      if (!mounted) return;
      _toast('已清空用户词库，切回打字窗口即生效');
    } catch (error) {
      _toast('清空失败：$error');
    }
  }

  Future<bool> _confirm({
    required String title,
    required String message,
    required String confirmLabel,
  }) async {
    final bool? ok = await showDialog<bool>(
      context: context,
      builder: (BuildContext context) => AlertDialog(
        title: Text(title),
        content: Text(message),
        actions: <Widget>[
          TextButton(
            onPressed: () => Navigator.of(context).pop(false),
            child: const Text('取消'),
          ),
          FilledButton(
            onPressed: () => Navigator.of(context).pop(true),
            child: Text(confirmLabel),
          ),
        ],
      ),
    );
    return ok ?? false;
  }

  void _toast(String text) {
    final ScaffoldMessengerState messenger = ScaffoldMessenger.of(context);
    messenger.hideCurrentSnackBar();
    messenger.showSnackBar(
      SnackBar(content: Text(text), duration: const Duration(seconds: 2)),
    );
  }

  @override
  Widget build(BuildContext context) {
    if (_loading) {
      // 注意：这里不能放不确定模式的 CircularProgressIndicator——
      // 它的无限动画会让 widget test 的 pumpAndSettle 永远等不完
      // （statuses() 里的 rootBundle/文件 IO 比看门狗慢）。状态加载
      // 通常几十毫秒，空一下再出卡片即可。
      return const SizedBox.shrink();
    }
    if (_error != null) {
      return Padding(
        padding: const EdgeInsets.symmetric(vertical: 24),
        child: Center(child: Text('词库状态读不出来：$_error')),
      );
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        for (final DictItemState item in _items) ...<Widget>[
          _buildEntryCard(item),
          const SizedBox(height: 16),
        ],
        if (widget.showClearCard) _buildClearCard(),
      ],
    );
  }

  /// 单个词库卡片：状态行 + 下载中进度条 + 下载/删除按钮 + 说明。
  Widget _buildEntryCard(DictItemState item) {
    final ThemeData theme = Theme.of(context);
    final DictEntry entry = item.entry;
    final bool isEnglish = entry.role == 'english';

    String sizeText(int bytes) {
      if (bytes <= 0) return '';
      if (bytes < 1024 * 1024) {
        return '（${(bytes / 1024).toStringAsFixed(0)}KB）';
      }
      return '（${(bytes / 1024 / 1024).toStringAsFixed(1)}MB）';
    }

    String statusText;
    if (item.downloading) {
      final String pct = item.total > 0
          ? ' ${(item.done * 100 / item.total).toStringAsFixed(0)}%'
          : '…';
      statusText = '${entry.name}：下载中$pct'
          '${item.done > 0 ? sizeText(item.done) : ''}';
    } else if (item.installed) {
      statusText = '${entry.name}：已安装${sizeText(item.bytes)}';
    } else {
      statusText = '${entry.name}：未安装';
    }

    final String downloadLabel = entry.size > 0
        ? '下载${entry.name}（约 ${(entry.size / 1024).toStringAsFixed(0)}KB）'
        : '下载${entry.name}';

    return SectionCard(
      title: isEnglish ? '英文候选' : '专业词库 · ${entry.name}',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text(statusText, style: theme.textTheme.bodyMedium),
          /* 启用开关：已下载的词库（英文/专业 alike）勾选才进候选。
             用 Row+Checkbox 而不是 CheckboxListTile：SectionCard 的
             DecoratedBox 背景会触发 ListTile 的 ink 不可见断言。 */
          if (item.installed && !item.downloading) ...<Widget>[
            const SizedBox(height: 4),
            Row(
              children: <Widget>[
                Checkbox(
                  value: item.enabled,
                  onChanged: (bool? v) => _toggleEnabled(entry, v ?? false),
                ),
                Flexible(
                  child: Text(
                    item.enabled
                        ? (isEnglish
                            ? '已启用：英文词进候选'
                            : '已启用：相关词进候选')
                        : (isEnglish
                            ? '已停用：英文词不进候选'
                            : '已停用：相关词不进候选'),
                    style: theme.textTheme.bodyMedium,
                  ),
                ),
              ],
            ),
          ],
          if (item.downloading) ...<Widget>[
            const SizedBox(height: 10),
            ClipRRect(
              borderRadius: BorderRadius.circular(4),
              child: LinearProgressIndicator(
                value: item.total > 0
                    ? (item.done / item.total).clamp(0.0, 1.0)
                    : null,
                minHeight: 6,
              ),
            ),
          ],
          const SizedBox(height: 12),
          if (item.downloading)
            FilledButton(
              onPressed: null,
              child: const Text('正在下载'),
            )
          else if (item.installed)
            OutlinedButton(
              onPressed: () => _remove(entry),
              child: Text('删除${entry.name}'),
            )
          else
            FilledButton(
              onPressed: () => _download(entry),
              child: Text(downloadLabel),
            ),
          if (entry.description.isNotEmpty) ...<Widget>[
            const SizedBox(height: 10),
            Text(
              entry.description,
              style: theme.textTheme.bodySmall
                  ?.copyWith(color: theme.colorScheme.onSurfaceVariant),
            ),
          ],
        ],
      ),
    );
  }

  Widget _buildClearCard() {
    final ThemeData theme = Theme.of(context);
    final String? dir = _dataDir;
    return SectionCard(
      title: '用户词库',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text(
            '清空后，已学习到的词频和自定义词都会删除，词典本身不受影响。',
            style: theme.textTheme.bodySmall
                ?.copyWith(color: theme.colorScheme.onSurfaceVariant),
          ),
          if (dir != null && dir.isNotEmpty) ...<Widget>[
            const SizedBox(height: 12),
            Container(
              width: double.infinity,
              padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
              decoration: BoxDecoration(
                color: theme.colorScheme.surface,
                borderRadius: BorderRadius.circular(8),
                border: Border.all(color: theme.colorScheme.outlineVariant),
              ),
              child: SelectableText(
                dir,
                style: const TextStyle(fontSize: 12.5, height: 1.4),
              ),
            ),
          ],
          const SizedBox(height: 14),
          FilledButton(
            onPressed: _clearUserDict,
            child: const Text('清空用户词库'),
          ),
        ],
      ),
    );
  }
}
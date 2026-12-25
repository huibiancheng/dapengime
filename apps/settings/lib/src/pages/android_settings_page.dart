import 'dart:async';

import 'package:material_ui/material_ui.dart';

import '../android_channel.dart';
import '../widgets/section_card.dart';

/// 安卓嵌入版设置页：由 IME 的 SettingsActivity（add-to-app）加载。
/// 与桌面版 SettingsPage 的差别：
///   - 安卓 IME 不读 config.json，所以没有每页候选数/翻页键这些项；
///   - 键盘布局、词库/语音包下载、清空词库都经 [AndroidNativeBridge]
///     走原生，下载进度从 EventChannel 推回来。
class AndroidSettingsPage extends StatefulWidget {
  const AndroidSettingsPage({super.key, this.bridgeOverride});

  /// 测试用：注入假桥，避免在测试里走真实平台通道。
  final AndroidNativeBridge? bridgeOverride;

  @override
  State<AndroidSettingsPage> createState() => _AndroidSettingsPageState();
}

class _AndroidSettingsPageState extends State<AndroidSettingsPage>
    with WidgetsBindingObserver {
  late final AndroidNativeBridge _bridge;
  StreamSubscription<ResourceEvent>? _events;

  bool _loading = true;
  String? _error;
  int _layoutMode = -1;
  DownloadableStatus _eng = DownloadableStatus.unknown;
  DownloadableStatus _voice = DownloadableStatus.unknown;
  int _engTotal = 0;
  int _voiceTotal = 0;
  String? _sandboxDir;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _bridge = widget.bridgeOverride ?? AndroidNativeBridge();
    _bootstrap();
    // 通道断开之类的流错误这里吞掉：状态可以重进页面再拉，不值得弹窗。
    _events = _bridge.events().listen(_onEvent, onError: (_) {});
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _events?.cancel();
    super.dispose();
  }

  /// 回到前台重拉一遍状态：下载可能在后台完成，
  /// 键盘长按「中/英」菜单也可能改过默认布局。
  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) _bootstrap();
  }

  Future<void> _bootstrap() async {
    try {
      final List<Object?> results = await Future.wait(<Future<Object?>>[
        _bridge.getLayoutMode(),
        _bridge.getEngStatus(),
        _bridge.getVoiceStatus(),
        _bridge.getSandboxDir(),
      ]);
      if (!mounted) return;
      setState(() {
        _layoutMode = results[0] as int;
        _eng = results[1] as DownloadableStatus;
        _voice = results[2] as DownloadableStatus;
        _sandboxDir = results[3] as String?;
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
      final DownloadableStatus eng = await _bridge.getEngStatus();
      final DownloadableStatus voice = await _bridge.getVoiceStatus();
      if (!mounted) return;
      setState(() {
        _eng = eng;
        _voice = voice;
        _engTotal = 0;
        _voiceTotal = 0;
      });
    } catch (_) {
      // 刷不出来就算了，下次事件或重进页面再试
    }
  }

  void _onEvent(ResourceEvent event) {
    if (!mounted) return;
    if (event.phase == 'progress') {
      setState(() {
        if (event.isEng) {
          _eng = DownloadableStatus(
              installed: false, bytes: event.done, downloading: true);
          _engTotal = event.total;
        } else if (event.isVoice) {
          _voice = DownloadableStatus(
              installed: false, bytes: event.done, downloading: true);
          _voiceTotal = event.total;
        }
      });
    } else if (event.phase == 'ready') {
      _refreshStatuses();
      _toast(event.isEng
          ? '英文词库已安装，下一次输入英文词就会进候选'
          : '语音包已安装，可以长按空格说话');
    } else if (event.phase == 'error') {
      _refreshStatuses();
      _toast('下载失败：${event.message ?? '未知原因'}');
    }
  }

  Future<void> _selectLayout(int mode) async {
    final int previous = _layoutMode;
    setState(() => _layoutMode = mode);
    try {
      await _bridge.setLayoutMode(mode);
    } catch (error) {
      if (!mounted) return;
      setState(() => _layoutMode = previous);
      _toast('切换布局失败：$error');
    }
  }

  Future<void> _download({required bool eng}) async {
    try {
      if (eng) {
        await _bridge.downloadEng();
      } else {
        await _bridge.downloadVoice();
      }
      if (!mounted) return;
      setState(() {
        if (eng) {
          _eng = const DownloadableStatus(
              installed: false, bytes: 0, downloading: true);
          _engTotal = 0;
        } else {
          _voice = const DownloadableStatus(
              installed: false, bytes: 0, downloading: true);
          _voiceTotal = 0;
        }
      });
    } catch (error) {
      _toast('发起下载失败：$error');
    }
  }

  Future<void> _removeResource({required bool eng}) async {
    final bool confirmed = await _confirm(
      title: eng ? '删除英文词库' : '删除语音包',
      message: eng
          ? '删除后英文词不再进候选，中文输入不受影响；\n随时可以在这里重新下载。'
          : '删除后语音输入暂时不可用，下次长按空格会重新下载。',
      confirmLabel: '删除',
    );
    if (!confirmed) return;
    try {
      if (eng) {
        await _bridge.removeEng();
      } else {
        await _bridge.removeVoice();
      }
      await _refreshStatuses();
      if (!mounted) return;
      _toast(eng ? '已删除英文词库' : '已删除语音包');
    } catch (error) {
      _toast('删除失败：$error');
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

  Future<void> _clearUserDict() async {
    final bool confirmed = await _confirm(
      title: '清空用户词库',
      message: '确定要删除所有学习到的词频和自定义词吗？',
      confirmLabel: '清空',
    );
    if (!confirmed) return;
    try {
      await _bridge.clearUserDict();
      if (!mounted) return;
      _toast('已清空用户词库');
    } catch (error) {
      _toast('清空失败：$error');
    }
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
    return Scaffold(
      appBar: AppBar(
        title: const Text('大鹏输入法 · 设置'),
        bottom: PreferredSize(
          preferredSize: const Size.fromHeight(1),
          child: Container(
            height: 1,
            color: Theme.of(context).colorScheme.outlineVariant,
          ),
        ),
      ),
      body: _buildBody(),
    );
  }

  Widget _buildBody() {
    if (_loading) {
      return const Center(child: CircularProgressIndicator());
    }
    if (_error != null) {
      return Center(
        child: Padding(
          padding: const EdgeInsets.all(32),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: <Widget>[
              const Icon(Icons.error_outline, size: 40),
              const SizedBox(height: 12),
              Text('连不上输入法原生侧：$_error', textAlign: TextAlign.center),
            ],
          ),
        ),
      );
    }

    final ThemeData theme = Theme.of(context);
    return Center(
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxWidth: 760),
        child: ListView(
          padding: const EdgeInsets.fromLTRB(24, 20, 24, 40),
          children: <Widget>[
            Text(
              '改动立即生效，不用重启输入法。',
              style: theme.textTheme.bodySmall
                  ?.copyWith(color: theme.colorScheme.onSurfaceVariant),
            ),
            const SizedBox(height: 16),
            _buildLayoutCard(),
            const SizedBox(height: 16),
            _buildResourceCard(
              title: '英文候选',
              nameLabel: '英文词库',
              status: _eng,
              total: _engTotal,
              eng: true,
              downloadLabel: '下载英文词库（约 400KB）',
              hint: '英文词库约 400KB，不随安装包分发，需要时从 GitHub 下载'
                  '（直连不通会自动换镜像）；下载后下一次输入英文词就会进候选，'
                  '不下载时英文输入没有候选，中文输入不受影响。',
            ),
            const SizedBox(height: 16),
            _buildResourceCard(
              title: '语音输入',
              nameLabel: '语音包',
              status: _voice,
              total: _voiceTotal,
              eng: false,
              downloadLabel: '下载语音包（约 30MB）',
              hint: '语音模型约 30MB，不随安装包分发，用到时才从 GitHub 下载'
                  '（直连不通会自动换镜像）；只下载模型，不上传任何输入内容。',
            ),
            const SizedBox(height: 16),
            _buildClearCard(),
          ],
        ),
      ),
    );
  }

  Widget _buildLayoutCard() {
    final ThemeData theme = Theme.of(context);
    return SectionCard(
      title: '键盘布局',
      // ListTile 家族把墨水/背景画在最近的 Material 上，SectionCard 的
      // Container 有底色会把它盖住（debug 下直接断言），垫一层透明 Material。
      child: Material(
        type: MaterialType.transparency,
        child: RadioGroup<int>(
          groupValue: _layoutMode,
          onChanged: (int? mode) {
            if (mode != null) _selectLayout(mode);
          },
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: <Widget>[
              for (final (int mode, String label) in const <(int, String)>[
                (0, '26 键全键盘'),
                (1, '9 键九宫格（拼音九键）'),
                (2, '声韵双拼（声母 + 韵母两页）'),
              ])
                RadioListTile<int>(
                  value: mode,
                  title: Text(label),
                  contentPadding: EdgeInsets.zero,
                ),
              const SizedBox(height: 8),
              Text(
                '键盘上长按左下角「中/英」也能随时切布局；这里定默认布局，'
                '改完收起键盘再点输入框生效。\n'
                '· 九宫格：2~9 是字母键（标着 ABC/DEF），1 是标点，空格长按说话，'
                '打数字走「符」→「123」。\n'
                '· 声韵双拼：第一页按声母（b p m f…zh ch sh…）或零声母成字韵母'
                '（a o e ai ang…），点声母后第二页只列它能拼的韵母，两键出一个音节，'
                '不用背字母映射；英文模式自动退回 26 键字母。',
                style: theme.textTheme.bodySmall
                    ?.copyWith(color: theme.colorScheme.onSurfaceVariant),
              ),
            ],
          ),
        ),
      ),
    );
  }

  /// 英文词库 / 语音包共用的卡片：状态行 + 下载中进度条 + 下载/删除按钮 + 说明。
  Widget _buildResourceCard({
    required String title,
    required String nameLabel,
    required DownloadableStatus status,
    required int total,
    required bool eng,
    required String downloadLabel,
    required String hint,
  }) {
    final ThemeData theme = Theme.of(context);
    // 英文词库按 KB 报，语音包按 MB 报，跟原 Java 页一致。
    String sizeText(int bytes) => eng
        ? '${(bytes / 1024).toStringAsFixed(0)}KB'
        : '${(bytes / 1048576).toStringAsFixed(1)}MB';

    String statusText;
    if (status.downloading) {
      final String pct = total > 0
          ? ' ${(status.bytes * 100 / total).toStringAsFixed(0)}%'
          : '…';
      statusText = '$nameLabel：下载中$pct'
          '${status.bytes > 0 ? '（${sizeText(status.bytes)}）' : ''}';
    } else if (status.installed) {
      statusText = '$nameLabel：已安装（${sizeText(status.bytes)}）';
    } else {
      statusText = '$nameLabel：未安装';
    }

    return SectionCard(
      title: title,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text(statusText, style: theme.textTheme.bodyMedium),
          if (status.downloading) ...<Widget>[
            const SizedBox(height: 10),
            ClipRRect(
              borderRadius: BorderRadius.circular(4),
              child: LinearProgressIndicator(
                value: total > 0
                    ? (status.bytes / total).clamp(0.0, 1.0)
                    : null,
                minHeight: 6,
              ),
            ),
          ],
          const SizedBox(height: 12),
          if (status.downloading)
            FilledButton(
              onPressed: null,
              child: const Text('正在下载'),
            )
          else if (status.installed)
            OutlinedButton(
              onPressed: () => _removeResource(eng: eng),
              child: Text('删除$nameLabel'),
            )
          else
            FilledButton(
              onPressed: () => _download(eng: eng),
              child: Text(downloadLabel),
            ),
          const SizedBox(height: 10),
          Text(
            hint,
            style: theme.textTheme.bodySmall
                ?.copyWith(color: theme.colorScheme.onSurfaceVariant),
          ),
        ],
      ),
    );
  }

  Widget _buildClearCard() {
    final ThemeData theme = Theme.of(context);
    final String? dir = _sandboxDir;
    return SectionCard(
      title: '用户词库',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Text(
            '清空后，已学习到的词频和自定义词都会删除，词典本身与语音包不受影响。',
            style: theme.textTheme.bodySmall
                ?.copyWith(color: theme.colorScheme.onSurfaceVariant),
          ),
          if (dir != null) ...<Widget>[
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
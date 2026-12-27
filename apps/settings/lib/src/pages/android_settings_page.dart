import 'package:material_ui/material_ui.dart';

import '../android_channel.dart';
import '../dict_bridge.dart';
import '../widgets/dictionary_section.dart';
import '../widgets/section_card.dart';

/// 安卓嵌入版设置页：由 IME 的 SettingsActivity（add-to-app）加载。
/// 底部 Tab（iOS 风格）分两块：
///   键盘：26 键 / 九宫格 / 声韵双拼 默认布局
///   词库：英文词库下载（原生桥代理）+ 清空用户词库
/// 与桌面版 SettingsPage 的差别：
///   - 安卓 IME 不读 config.json，所以没有每页候选数/翻页键这些项；
///   - 词库卡片与桌面端共用 [DictionarySection]，只是后端走原生桥
///     （[AndroidDictBackend]），下载进度从 EventChannel 推回来。
class AndroidSettingsPage extends StatefulWidget {
  const AndroidSettingsPage({super.key, this.bridgeOverride});

  /// 测试用：注入假桥，避免在测试里走真实平台通道。
  final AndroidNativeBridge? bridgeOverride;

  @override
  State<AndroidSettingsPage> createState() => _AndroidSettingsPageState();
}

class _AndroidSettingsPageState extends State<AndroidSettingsPage>
    with WidgetsBindingObserver, SingleTickerProviderStateMixin {
  late final AndroidNativeBridge _bridge;
  late final AndroidDictBackend _dictBackend;
  late final TabController _tab;

  bool _loading = true;
  String? _error;
  int _layoutMode = -1;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _bridge = widget.bridgeOverride ?? AndroidNativeBridge();
    _dictBackend = AndroidDictBackend(bridge: _bridge);
    _tab = TabController(length: 2, vsync: this);
    _tab.addListener(() {
      if (!_tab.indexIsChanging) setState(() {});
    });
    _bootstrap();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _tab.dispose();
    _dictBackend.dispose();
    super.dispose();
  }

  /// 回到前台重拉一遍布局状态：键盘长按「中/英」菜单也可能改过默认布局。
  /// （词库状态由 DictionarySection 自己在回前台时刷新。）
  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) _bootstrap();
  }

  Future<void> _bootstrap() async {
    try {
      final int mode = await _bridge.getLayoutMode();
      if (!mounted) return;
      setState(() {
        _layoutMode = mode;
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
      ),
      body: _buildBody(),
      bottomNavigationBar: _loading || _error != null
          ? null
          : NavigationBar(
              selectedIndex: _tab.index,
              onDestinationSelected: (int i) => _tab.animateTo(i),
              destinations: const <Widget>[
                NavigationDestination(
                  icon: Icon(Icons.keyboard_outlined),
                  selectedIcon: Icon(Icons.keyboard),
                  label: '键盘',
                ),
                NavigationDestination(
                  icon: Icon(Icons.menu_book_outlined),
                  selectedIcon: Icon(Icons.menu_book),
                  label: '词库',
                ),
              ],
            ),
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

    return TabBarView(
      controller: _tab,
      children: <Widget>[
        _buildKeyboardTab(),
        _buildDictTab(),
      ],
    );
  }

  Widget _pageFrame(List<Widget> children) {
    return Center(
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxWidth: 760),
        child: ListView(
          padding: const EdgeInsets.fromLTRB(24, 20, 24, 40),
          children: children,
        ),
      ),
    );
  }

  // ------------------------------------------------------------------
  // Tab 1：键盘（默认布局）
  // ------------------------------------------------------------------
  Widget _buildKeyboardTab() {
    final ThemeData theme = Theme.of(context);
    return _pageFrame(<Widget>[
      Text(
        '改动立即生效，不用重启输入法。',
        style: theme.textTheme.bodySmall
            ?.copyWith(color: theme.colorScheme.onSurfaceVariant),
      ),
      const SizedBox(height: 16),
      _buildLayoutCard(),
    ]);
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
                '· 九宫格：2~9 是字母键（标着 ABC/DEF），1 是标点，'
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

  // ------------------------------------------------------------------
  // Tab 2：词库（英文词库下载 + 清空用户词库）
  // ------------------------------------------------------------------
  Widget _buildDictTab() {
    return _pageFrame(<Widget>[
      Text(
        '词库下载后立即生效，不用重启输入法；直连 GitHub 不通时会自动换镜像。',
        style: Theme.of(context).textTheme.bodySmall?.copyWith(
              color: Theme.of(context).colorScheme.onSurfaceVariant,
            ),
      ),
      const SizedBox(height: 16),
      DictionarySection(backend: _dictBackend),
    ]);
  }
}
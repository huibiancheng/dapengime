import 'dart:io';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import '../config.dart';
import '../config_store.dart';
import '../dict_bridge.dart';
import '../key_names.dart';
import '../widgets/candidate_preview.dart';
import '../widgets/dictionary_section.dart';
import '../widgets/section_card.dart';

/// 桌面端设置页（Linux / Windows / macOS）：顶部 Tab 分三块——
///   输入：候选词个数、翻页键（保存后切回打字窗口生效）
///   词库：英文词库 + 专业词库按需下载、清空用户词库（立即生效）
///   配置：配置文件位置
/// 移动端（安卓嵌入版）是另一套底部 Tab 的 [AndroidSettingsPage]，
/// 两端共用 [DictionarySection] 的词库卡片。
class SettingsPage extends StatefulWidget {
  const SettingsPage({
    super.key,
    this.repositoryOverride,
    this.dictBackendOverride,
  });

  /// 测试用：注入内存实现，避免在测试里做真实文件 IO
  final ConfigRepository? repositoryOverride;

  /// 测试用：注入词库后端（默认按配置目录建 [DesktopDictBackend]）
  final DictBackend? dictBackendOverride;

  @override
  State<SettingsPage> createState() => _SettingsPageState();
}

class _SettingsPageState extends State<SettingsPage>
    with SingleTickerProviderStateMixin {
  ConfigRepository? _store;
  ImeConfig _saved = const ImeConfig();
  ImeConfig _draft = const ImeConfig();
  bool _loading = true;
  bool _saving = false;
  String? _error;

  late final TabController _tabController;
  DictBackend? _dictBackend;

  bool get _dirty => _draft != _saved;
  bool get _isDefault => _draft == const ImeConfig();

  @override
  void initState() {
    super.initState();
    _tabController = TabController(length: 3, vsync: this);
    _tabController.addListener(() {
      // Tab 切换时重建底栏（保存条只在「输入」页出现）
      if (!_tabController.indexIsChanging) setState(() {});
    });
    _bootstrap();
  }

  @override
  void dispose() {
    _tabController.dispose();
    _dictBackend?.dispose();
    super.dispose();
  }

  Future<void> _bootstrap() async {
    try {
      final ConfigRepository store = widget.repositoryOverride ??
          ConfigStore(await resolveConfigLocation());
      final ImeConfig config = await store.load();
      if (!mounted) return;
      setState(() {
        _store = store;
        _saved = config;
        _draft = config;
        _loading = false;
      });
      _dictBackend = widget.dictBackendOverride ??
          DesktopDictBackend(store.location.directory);
    } catch (error) {
      if (!mounted) return;
      setState(() {
        _error = error is UnsupportedError ? error.message : '$error';
        _loading = false;
      });
    }
  }

  Future<void> _save() async {
    final ConfigRepository? store = _store;
    if (store == null || _saving) return;
    setState(() => _saving = true);
    try {
      await store.save(_draft);
      if (!mounted) return;
      setState(() {
        _saved = _draft;
        _saving = false;
      });
      _toast('已保存，切回编辑窗口即生效');
    } catch (error) {
      if (!mounted) return;
      setState(() => _saving = false);
      _toast('保存失败：$error');
    }
  }

  void _toast(String text) {
    final ScaffoldMessengerState messenger = ScaffoldMessenger.of(context);
    messenger.hideCurrentSnackBar();
    messenger.showSnackBar(
      SnackBar(content: Text(text), duration: const Duration(seconds: 2)),
    );
  }

  Future<void> _openDirectory() async {
    final ConfigRepository? store = _store;
    if (store == null) return;
    final String dir = store.location.directory;
    try {
      if (Platform.isWindows) {
        await Process.run('explorer', <String>[dir]);
      } else if (Platform.isMacOS) {
        await Process.run('open', <String>[dir]);
      } else if (Platform.isLinux) {
        await Process.run('xdg-open', <String>[dir]);
      }
    } catch (_) {
      // 打不开就算了，路径本身是可选中的，用户可以自己复制
    }
  }

  Future<void> _copyPath() async {
    final ConfigRepository? store = _store;
    if (store == null) return;
    await Clipboard.setData(ClipboardData(text: store.location.file.path));
    if (!mounted) return;
    _toast('已复制配置路径');
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(
        title: const Text('大鹏输入法 · 设置'),
        bottom: TabBar(
          controller: _tabController,
          tabs: const <Widget>[
            Tab(text: '输入'),
            Tab(text: '词库'),
            Tab(text: '配置'),
          ],
        ),
      ),
      body: _buildBody(),
      bottomNavigationBar:
          _loading || _error != null || _tabController.index != 0
              ? null
              : _buildSaveBar(),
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
              Text('读不到配置文件位置：$_error', textAlign: TextAlign.center),
            ],
          ),
        ),
      );
    }

    return TabBarView(
      controller: _tabController,
      children: <Widget>[
        _buildInputTab(),
        _buildDictTab(),
        _buildConfigTab(),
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
  // Tab 1：输入（候选词个数、翻页键）
  // ------------------------------------------------------------------
  Widget _buildInputTab() {
    return _pageFrame(<Widget>[
      Text(
        '改动保存后，切回正在打字的窗口即可生效，不用重启。',
        style: Theme.of(context).textTheme.bodySmall?.copyWith(
              color: Theme.of(context).colorScheme.onSurfaceVariant,
            ),
      ),
      const SizedBox(height: 16),
      _buildCandidateCard(),
      const SizedBox(height: 16),
      _buildPageKeyCard(),
    ]);
  }

  Widget _buildCandidateCard() {
    final ThemeData theme = Theme.of(context);
    return SectionCard(
      title: '候选词',
      subtitle: '每页显示几个候选，用数字键 1-9 直选',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Wrap(
            spacing: 8,
            runSpacing: 8,
            children: <Widget>[
              for (int n = ImeConfig.minCandidatesPerPage;
                  n <= ImeConfig.maxCandidatesPerPage;
                  n++)
                ChoiceChip(
                  label: Text('$n'),
                  selected: _draft.candidatesPerPage == n,
                  showCheckmark: false,
                  onSelected: (_) {
                    setState(() {
                      _draft = _draft.copyWith(candidatesPerPage: n);
                    });
                  },
                ),
            ],
          ),
          const SizedBox(height: 16),
          CandidatePreview(pageSize: _draft.candidatesPerPage),
          const SizedBox(height: 8),
          Text(
            '预览：输入 qi 时的第 1 页。每页越少，翻页越多；每页越多，'
            '候选窗越宽。',
            style: theme.textTheme.bodySmall?.copyWith(
              color: theme.colorScheme.onSurfaceVariant,
            ),
          ),
        ],
      ),
    );
  }

  Widget _buildPageKeyCard() {
    final ThemeData theme = Theme.of(context);
    return SectionCard(
      title: '翻页键',
      subtitle: '上一页 / 下一页，翻到边界时对应的箭头会灰显',
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          for (final PageKeyPreset preset in kPageKeyPresets) ...<Widget>[
            _PresetTile(
              preset: preset,
              selected: preset.matches(_draft.pagePrevKeys, _draft.pageNextKeys),
              onTap: () {
                setState(() {
                  _draft = _draft.copyWith(
                    pagePrevKeys: preset.prev,
                    pageNextKeys: preset.next,
                  );
                });
              },
            ),
            const SizedBox(height: 8),
          ],
          const SizedBox(height: 4),
          Row(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: <Widget>[
              Container(
                width: 2,
                height: 15,
                margin: const EdgeInsets.only(top: 2, right: 8),
                decoration: BoxDecoration(
                  color: theme.colorScheme.primary.withValues(alpha: 0.45),
                  borderRadius: BorderRadius.circular(1),
                ),
              ),
              Expanded(
                child: Text(
                  'PageUp / PageDown 始终可用，不占上面这些键位。'
                  '候选窗右侧的翻页箭头也可以直接用鼠标点。',
                  style: theme.textTheme.bodySmall?.copyWith(
                    color: theme.colorScheme.onSurfaceVariant,
                  ),
                ),
              ),
            ],
          ),
        ],
      ),
    );
  }

  // ------------------------------------------------------------------
  // Tab 2：词库（下载 + 清空用户词库）
  // ------------------------------------------------------------------
  Widget _buildDictTab() {
    final DictBackend? backend = _dictBackend;
    if (backend == null) {
      return const Center(child: CircularProgressIndicator());
    }
    return _pageFrame(<Widget>[
      Text(
        '词库下载后立即生效，不用重启输入法；直连 GitHub 不通时会自动换镜像。',
        style: Theme.of(context).textTheme.bodySmall?.copyWith(
              color: Theme.of(context).colorScheme.onSurfaceVariant,
            ),
      ),
      const SizedBox(height: 16),
      DictionarySection(backend: backend),
    ]);
  }

  // ------------------------------------------------------------------
  // Tab 3：配置（配置文件位置）
  // ------------------------------------------------------------------
  Widget _buildConfigTab() {
    return _pageFrame(<Widget>[
      _buildConfigFileCard(),
    ]);
  }

  Widget _buildConfigFileCard() {
    final ThemeData theme = Theme.of(context);
    final ConfigRepository? store = _store;
    if (store == null) return const SizedBox.shrink();

    return SectionCard(
      title: '配置文件',
      subtitle: store.location.note,
      trailing: Row(
        mainAxisSize: MainAxisSize.min,
        children: <Widget>[
          TextButton(
            onPressed: _copyPath,
            child: const Text('复制路径'),
          ),
          if (!Platform.isAndroid && !Platform.isIOS)
            TextButton(
              onPressed: _openDirectory,
              child: const Text('打开目录'),
            ),
        ],
      ),
      child: Container(
        width: double.infinity,
        padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
        decoration: BoxDecoration(
          color: theme.colorScheme.surface,
          borderRadius: BorderRadius.circular(8),
          border: Border.all(color: theme.colorScheme.outlineVariant),
        ),
        child: SelectableText(
          store.location.file.path,
          style: const TextStyle(fontSize: 12.5, height: 1.4),
        ),
      ),
    );
  }

  Widget _buildSaveBar() {
    final ThemeData theme = Theme.of(context);
    final ColorScheme scheme = theme.colorScheme;

    return Container(
      decoration: BoxDecoration(
        color: scheme.surface,
        border: Border(top: BorderSide(color: scheme.outlineVariant)),
      ),
      child: SafeArea(
        top: false,
        // heightFactor: 1 很关键：Center 默认会撑满可用高度，
        // 底栏一旦撑满，Scaffold 给 body 的高度就变成 0，列表整片不可见。
        child: Center(
          heightFactor: 1,
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 760),
            child: Padding(
              padding: const EdgeInsets.fromLTRB(24, 12, 24, 12),
              child: Row(
                children: <Widget>[
                  Container(
                    width: 8,
                    height: 8,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: _dirty ? scheme.tertiary : scheme.primary,
                    ),
                  ),
                  const SizedBox(width: 8),
                  Text(
                    _dirty ? '有未保存的改动' : '配置已是最新',
                    style: theme.textTheme.bodySmall?.copyWith(
                      color: scheme.onSurfaceVariant,
                    ),
                  ),
                  const Spacer(),
                  TextButton(
                    onPressed: _isDefault
                        ? null
                        : () => setState(() => _draft = const ImeConfig()),
                    child: const Text('恢复默认'),
                  ),
                  const SizedBox(width: 8),
                  FilledButton(
                    onPressed: _dirty && !_saving ? _save : null,
                    child: _saving
                        ? const SizedBox(
                            width: 16,
                            height: 16,
                            child: CircularProgressIndicator(strokeWidth: 2),
                          )
                        : const Text('保存'),
                  ),
                ],
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class _PresetTile extends StatelessWidget {
  const _PresetTile({
    required this.preset,
    required this.selected,
    required this.onTap,
  });

  final PageKeyPreset preset;
  final bool selected;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final ThemeData theme = Theme.of(context);
    final ColorScheme scheme = theme.colorScheme;

    return InkWell(
      onTap: onTap,
      borderRadius: BorderRadius.circular(12),
      child: Container(
        padding: const EdgeInsets.fromLTRB(14, 11, 14, 11),
        decoration: BoxDecoration(
          color: selected ? scheme.primary.withValues(alpha: 0.07) : null,
          borderRadius: BorderRadius.circular(12),
          border: Border.all(
            color: selected ? scheme.primary : scheme.outlineVariant,
            width: selected ? 1.4 : 1,
          ),
        ),
        child: Row(
          children: <Widget>[
            SizedBox(
              width: 18,
              height: 18,
              child: Stack(
                alignment: Alignment.center,
                children: <Widget>[
                  Container(
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      border: Border.all(
                        color: selected ? scheme.primary : scheme.outline,
                        width: 1.5,
                      ),
                    ),
                  ),
                  if (selected)
                    Container(
                      width: 9,
                      height: 9,
                      decoration: BoxDecoration(
                        shape: BoxShape.circle,
                        color: scheme.primary,
                      ),
                    ),
                ],
              ),
            ),
            const SizedBox(width: 12),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: <Widget>[
                  Row(
                    children: <Widget>[
                      Text(
                        preset.keysLabel,
                        style: theme.textTheme.titleSmall?.copyWith(
                          fontWeight: FontWeight.w600,
                        ),
                      ),
                      const SizedBox(width: 8),
                      Text(
                        preset.title,
                        style: theme.textTheme.bodySmall?.copyWith(
                          color: scheme.onSurfaceVariant,
                        ),
                      ),
                    ],
                  ),
                  const SizedBox(height: 2),
                  Text(
                    preset.note,
                    style: theme.textTheme.bodySmall?.copyWith(
                      color: scheme.onSurfaceVariant,
                    ),
                  ),
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }
}
import 'package:dapeng_settings/src/config.dart';
import 'package:dapeng_settings/src/config_store.dart';
import 'package:dapeng_settings/src/dict_bridge.dart';
import 'package:dapeng_settings/src/dict_manifest.dart';
import 'package:dapeng_settings/src/pages/settings_page.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';

/// 假词库后端： canned 状态，零 IO——widget test 里确定性渲染。
class _FakeDictBackend implements DictBackend {
  _FakeDictBackend({this.proInstalled = false, this.engInstalled = false});

  /// 专业词库条目是否已安装（测试勾选框场景用）。
  bool proInstalled;

  /// 英文词库条目是否已安装。
  bool engInstalled;

  /// 当前启用状态（setEnabledDict 会改它，模拟清单写盘）。
  bool proEnabled = true;
  bool engEnabled = true;

  /// setEnabledDict 的调用记录：[id, enabled]。
  final List<List<Object?>> enabledCalls = <List<Object?>>[];

  @override
  String get dataDir => '/fake-data';

  @override
  Future<List<DictItemState>> statuses() async {
    return <DictItemState>[
      DictItemState(
        entry: const DictEntry(
          id: 'english',
          name: '英文词库',
          url: 'https://example.invalid/eng.bin',
          size: 408991,
          sha256: 'x',
          role: 'english',
          targetName: 'eng.bin',
        ),
        installed: engInstalled,
        enabled: engEnabled,
      ),
      DictItemState(
        entry: const DictEntry(
          id: 'it',
          name: '信息技术词库',
          url: 'https://example.invalid/pro_it.txt',
          size: 536763,
          sha256: 'x',
          role: 'pro',
          targetName: 'pro/pro_it.txt',
        ),
        installed: proInstalled,
        enabled: proEnabled,
      ),
    ];
  }

  @override
  Stream<DictEvent> events() => const Stream<DictEvent>.empty();

  @override
  Future<void> download(DictEntry entry) async {}

  @override
  Future<void> remove(DictEntry entry) async {}

  @override
  Future<void> setEnabledDict(String id, bool enabled) async {
    enabledCalls.add(<Object?>[id, enabled]);
    if (id == 'english') {
      engEnabled = enabled;
    } else {
      proEnabled = enabled;
    }
  }

  @override
  Future<void> clearUserDict() async {}

  @override
  void dispose() {}
}

Future<MemoryConfigRepository> _pumpPage(
  WidgetTester tester, {
  ImeConfig initial = const ImeConfig(),
  DictBackend? backend,
}) async {
  // 三张卡片加起来比默认 800x600 高，放大测试画布，
  // 免得 ListView 把下面的卡片判成 offstage 导致 finder 找不到。
  tester.view.physicalSize = const Size(1000, 1000);
  tester.view.devicePixelRatio = 1.0;
  addTearDown(tester.view.reset);

  final MemoryConfigRepository repo = MemoryConfigRepository(initial);
  await tester.pumpWidget(
    MaterialApp(
      home: SettingsPage(
        repositoryOverride: repo,
        dictBackendOverride: backend ?? _FakeDictBackend(),
      ),
    ),
  );
  await tester.pumpAndSettle();
  return repo;
}

void main() {
  testWidgets('设置页能正常渲染：输入页两张卡片 + 底栏都在',
      (WidgetTester tester) async {
    await _pumpPage(tester);

    expect(find.text('候选词'), findsOneWidget);
    expect(find.text('翻页键'), findsOneWidget);
    expect(find.text('配置已是最新'), findsOneWidget);
    // 顶部 Tab 在
    expect(find.text('输入'), findsOneWidget);
    expect(find.text('词库'), findsOneWidget);
    expect(find.text('配置'), findsOneWidget);
  });

  testWidgets('配置文件卡片在「配置」Tab', (WidgetTester tester) async {
    await _pumpPage(tester);

    // 默认在「输入」页，配置文件卡片还不可见
    expect(find.text('配置文件'), findsNothing);
    await tester.tap(find.text('配置'));
    await tester.pumpAndSettle();
    expect(find.text('配置文件'), findsOneWidget);
    // 离开输入页后保存条收起
    expect(find.text('配置已是最新'), findsNothing);
  });

  testWidgets('词库 Tab 渲染下载卡片与清空用户词库',
      (WidgetTester tester) async {
    await _pumpPage(tester);

    await tester.tap(find.text('词库'));
    await tester.pumpAndSettle();

    expect(find.text('英文候选'), findsOneWidget);
    expect(find.textContaining('英文词库：未安装'), findsOneWidget);
    expect(find.text('用户词库'), findsOneWidget);
    expect(find.widgetWithText(FilledButton, '清空用户词库'), findsOneWidget);
    // 专业词库条目来自内置清单（信息技术/医学/法律…）
    expect(find.textContaining('信息技术词库'), findsWidgets);
    // 未安装时不渲染启用勾选框
    expect(find.byType(Checkbox), findsNothing);
  });

  testWidgets('专业词库已安装：出启用勾选框，取消勾选后停用',
      (WidgetTester tester) async {
    final _FakeDictBackend backend = _FakeDictBackend(proInstalled: true);
    await _pumpPage(tester, backend: backend);

    await tester.tap(find.text('词库'));
    await tester.pumpAndSettle();

    // 已安装 → 勾选框出现，默认启用
    expect(find.text('已启用：相关词进候选'), findsOneWidget);
    expect(find.byType(Checkbox), findsOneWidget);

    // 取消勾选 → 后端收到 (it, false)，状态刷新为停用
    await tester.tap(find.byType(Checkbox));
    await tester.pumpAndSettle();
    expect(backend.enabledCalls, hasLength(1));
    expect(backend.enabledCalls.single[0], 'it');
    expect(backend.enabledCalls.single[1], isFalse);
    expect(find.text('已停用：相关词不进候选'), findsOneWidget);

    // 再勾上 → (it, true) 恢复启用
    await tester.tap(find.byType(Checkbox));
    await tester.pumpAndSettle();
    expect(backend.enabledCalls, hasLength(2));
    expect(backend.enabledCalls.last[1], isTrue);
    expect(find.text('已启用：相关词进候选'), findsOneWidget);
  });

  testWidgets('英文词库已安装也出勾选框，停用后英文词不进候选',
      (WidgetTester tester) async {
    final _FakeDictBackend backend =
        _FakeDictBackend(engInstalled: true);
    await _pumpPage(tester, backend: backend);

    await tester.tap(find.text('词库'));
    await tester.pumpAndSettle();

    // 英文词库卡片也有启用勾选框（默认启用）
    expect(find.text('已启用：英文词进候选'), findsOneWidget);

    // 取消勾选 → (english, false)，文案变停用
    await tester.tap(find.byType(Checkbox).first);
    await tester.pumpAndSettle();
    expect(backend.enabledCalls, hasLength(1));
    expect(backend.enabledCalls.single[0], 'english');
    expect(backend.enabledCalls.single[1], isFalse);
    expect(find.text('已停用：英文词不进候选'), findsOneWidget);
  });

  testWidgets('改候选数后保存，仓库里是新值', (WidgetTester tester) async {
    final MemoryConfigRepository repo = await _pumpPage(tester);

    await tester.tap(find.widgetWithText(ChoiceChip, '6'));
    await tester.pumpAndSettle();
    expect(find.text('有未保存的改动'), findsOneWidget);

    await tester.tap(find.widgetWithText(FilledButton, '保存'));
    await tester.pumpAndSettle();

    expect(repo.value.candidatesPerPage, 6);
    expect(repo.value.pagePrevKeys, <String>['Minus'], reason: '没动翻页键就该保持默认');
    expect(find.text('配置已是最新'), findsOneWidget);
  });

  testWidgets('换翻页键预设并保存', (WidgetTester tester) async {
    final MemoryConfigRepository repo = await _pumpPage(tester);

    await tester.tap(find.text('方括号'));
    await tester.pumpAndSettle();
    await tester.tap(find.widgetWithText(FilledButton, '保存'));
    await tester.pumpAndSettle();

    expect(repo.value.pagePrevKeys, <String>['LeftBracket']);
    expect(repo.value.pageNextKeys, <String>['RightBracket']);
    expect(repo.value.candidatesPerPage, 9);
  });

  testWidgets('候选条预览跟随每页数变化', (WidgetTester tester) async {
    await _pumpPage(tester);

    // 默认 9 个：第 9 个样例字"企"在预览里
    expect(find.textContaining('企', findRichText: true), findsOneWidget);

    await tester.tap(find.widgetWithText(ChoiceChip, '5'));
    await tester.pumpAndSettle();

    // 5 个时"企"不该再出现
    expect(find.textContaining('企', findRichText: true), findsNothing);
    expect(find.textContaining('器', findRichText: true), findsOneWidget);
  });

  testWidgets('恢复默认能退回 9 个 / - =', (WidgetTester tester) async {
    final MemoryConfigRepository repo = await _pumpPage(
      tester,
      initial: const ImeConfig(
        candidatesPerPage: 4,
        pagePrevKeys: <String>['Comma'],
        pageNextKeys: <String>['Period'],
      ),
    );

    await tester.tap(find.text('恢复默认'));
    await tester.pumpAndSettle();
    expect(find.text('有未保存的改动'), findsOneWidget);

    await tester.tap(find.widgetWithText(FilledButton, '保存'));
    await tester.pumpAndSettle();

    expect(repo.value, const ImeConfig());
  });
}

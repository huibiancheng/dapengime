import 'package:dapeng_settings/src/android_channel.dart';
import 'package:dapeng_settings/src/dict_bridge.dart';
import 'package:dapeng_settings/src/dict_manifest.dart';
import 'package:dapeng_settings/src/pages/android_settings_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';

/// 假桥：词库下载已移到 Dart 侧（[FileDictBackend]），原生桥只剩布局、
/// 清空用户词库、沙盒目录三件事。记录调用、回放预设值。
class _FakeBridge extends AndroidNativeBridge {
  _FakeBridge() : super(methodChannel: const MethodChannel('fake/native'));

  final List<String> calls = <String>[];
  int layoutMode = 0;

  @override
  Future<int> getLayoutMode() async => layoutMode;

  @override
  Future<void> setLayoutMode(int mode) async {
    calls.add('setLayoutMode:$mode');
    layoutMode = mode;
  }

  @override
  Future<void> clearUserDict() async => calls.add('clearUserDict');

  @override
  Future<String?> getSandboxDir() async => '/data/data/com.dapeng.ime/files';
}

/// 假词库后端：canned 状态，零 IO——widget test 里确定性渲染。
class _FakeDictBackend implements DictBackend {
  _FakeDictBackend({this.proInstalled = false, this.engInstalled = false});

  bool proInstalled;
  bool engInstalled;
  bool proEnabled = true;
  bool engEnabled = true;

  /// setEnabledDict 的调用记录：[id, enabled]。
  final List<List<Object?>> enabledCalls = <List<Object?>>[];

  /// clearUserDict 的调用次数。
  int clearCalls = 0;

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
          size: 5719830,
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
  Future<void> clearUserDict() async => clearCalls++;

  @override
  void dispose() {}
}

Future<_FakeBridge> _pumpPage(
  WidgetTester tester, {
  _FakeBridge? bridge,
  _FakeDictBackend? backend,
}) async {
  // 词库卡片比默认 800x600 高，放大测试画布，免得 ListView 把下面卡片判成
  // offstage 导致 finder 找不到。
  tester.view.physicalSize = const Size(1000, 1800);
  tester.view.devicePixelRatio = 1.0;
  addTearDown(tester.view.reset);

  final _FakeBridge b = bridge ?? _FakeBridge();
  await tester.pumpWidget(
    MaterialApp(
      home: AndroidSettingsPage(
        bridgeOverride: b,
        dictBackendOverride: backend ?? _FakeDictBackend(),
      ),
    ),
  );
  await tester.pumpAndSettle();
  return b;
}

/// 切到底部「词库」Tab。假后端零 IO，pumpAndSettle 即可落树。
Future<void> _openDictTab(WidgetTester tester) async {
  await tester.tap(find.text('词库'));
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('页面渲染：键盘 Tab 有布局卡，词库 Tab 有词库卡与清空卡',
      (WidgetTester tester) async {
    await _pumpPage(tester);

    // 默认在「键盘」Tab
    expect(find.text('键盘布局'), findsOneWidget);
    expect(find.text('英文候选'), findsNothing);

    await _openDictTab(tester);
    // 英文 + 专业词库卡片都渲染（统一 JSON 清单驱动，安卓不再只有英文）
    expect(find.text('英文候选'), findsOneWidget);
    expect(find.textContaining('信息技术词库'), findsWidgets);
    expect(find.text('用户词库'), findsOneWidget);
    expect(find.widgetWithText(FilledButton, '清空用户词库'), findsOneWidget);
    // 未安装时不渲染启用勾选框
    expect(find.byType(Checkbox), findsNothing);
  });

  testWidgets('切换布局会写回原生侧', (WidgetTester tester) async {
    final _FakeBridge bridge = await _pumpPage(tester);

    await tester.tap(find.text('9 键九宫格（拼音九键）'));
    await tester.pumpAndSettle();

    expect(bridge.calls, contains('setLayoutMode:1'));
    expect(bridge.layoutMode, 1);
  });

  testWidgets('清空用户词库要走确认对话框', (WidgetTester tester) async {
    final _FakeDictBackend backend = _FakeDictBackend();
    await _pumpPage(tester, backend: backend);
    await _openDictTab(tester);

    await tester.tap(find.widgetWithText(FilledButton, '清空用户词库'));
    await tester.pumpAndSettle();
    expect(
        find.textContaining('确定要删除所有学习到的词频和自定义词吗？'),
        findsOneWidget);
    expect(backend.clearCalls, 0, reason: '没确认就不该清');

    await tester.tap(find.widgetWithText(FilledButton, '清空'));
    await tester.pumpAndSettle();
    expect(backend.clearCalls, 1);
    expect(find.textContaining('已清空用户词库'), findsOneWidget);
  });

  testWidgets('专业词库已安装：出启用勾选框，取消勾选后停用',
      (WidgetTester tester) async {
    final _FakeDictBackend backend = _FakeDictBackend(proInstalled: true);
    await _pumpPage(tester, backend: backend);
    await _openDictTab(tester);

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
    final _FakeDictBackend backend = _FakeDictBackend(engInstalled: true);
    await _pumpPage(tester, backend: backend);
    await _openDictTab(tester);

    expect(find.text('已启用：英文词进候选'), findsOneWidget);

    await tester.tap(find.byType(Checkbox).first);
    await tester.pumpAndSettle();
    expect(backend.enabledCalls, hasLength(1));
    expect(backend.enabledCalls.single[0], 'english');
    expect(backend.enabledCalls.single[1], isFalse);
    expect(find.text('已停用：英文词不进候选'), findsOneWidget);
  });
}

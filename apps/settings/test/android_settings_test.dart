import 'dart:async';

import 'package:dapeng_settings/src/android_channel.dart';
import 'package:dapeng_settings/src/pages/android_settings_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';

/// 假桥：记录调用、回放预设状态，事件流由测试直接推。
class _FakeBridge extends AndroidNativeBridge {
  _FakeBridge()
      : super(
          methodChannel: const MethodChannel('fake/native'),
          eventChannel: const EventChannel('fake/events'),
        );

  final List<String> calls = <String>[];
  final StreamController<ResourceEvent> controller =
      StreamController<ResourceEvent>.broadcast();

  int layoutMode = 0;
  DownloadableStatus eng = const DownloadableStatus(
      installed: false, bytes: 0, downloading: false);

  @override
  Future<int> getLayoutMode() async => layoutMode;

  @override
  Future<void> setLayoutMode(int mode) async {
    calls.add('setLayoutMode:$mode');
    layoutMode = mode;
  }

  @override
  Future<DownloadableStatus> getEngStatus() async => eng;

  @override
  Future<void> downloadEng() async => calls.add('downloadEng');

  @override
  Future<void> removeEng() async => calls.add('removeEng');

  @override
  Future<void> clearUserDict() async => calls.add('clearUserDict');

  @override
  Future<String?> getSandboxDir() async => '/data/data/com.dapeng.ime/files';

  @override
  Stream<ResourceEvent> events() => controller.stream;
}

Future<_FakeBridge> _pumpPage(WidgetTester tester, {_FakeBridge? bridge}) async {
  // 卡片比默认 800x600 高，放大测试画布，
  // 免得 ListView 把下面的卡片判成 offstage 导致 finder 找不到。
  tester.view.physicalSize = const Size(1000, 1800);
  tester.view.devicePixelRatio = 1.0;
  addTearDown(tester.view.reset);

  final _FakeBridge b = bridge ?? _FakeBridge();
  await tester.pumpWidget(
    MaterialApp(home: AndroidSettingsPage(bridgeOverride: b)),
  );
  await tester.pumpAndSettle();
  addTearDown(b.controller.close);
  return b;
}

/// 切到底部「词库」Tab 并等内容落树。
/// DictionarySection 的初始状态要走 rootBundle 加载（真实时间 IO），
/// 而 pump 走的是测试假时钟——纯 pump 循环可能等不到 IO 完成。
/// 用 runAsync 让真实事件循环推进，再 pump 重建。
Future<void> _openDictTab(WidgetTester tester) async {
  await tester.tap(find.text('词库'));
  await tester.pumpAndSettle();
  for (int i = 0; i < 60 && find.text('英文候选').evaluate().isEmpty; i++) {
    await tester.runAsync(
        () => Future<void>.delayed(const Duration(milliseconds: 10)));
    await tester.pump();
  }
  await tester.pumpAndSettle();
}

void main() {
  group('ResourceEvent.parse', () {
    test('正常 Map 按字段解析', () {
      final ResourceEvent e = ResourceEvent.parse(<String, Object>{
        'kind': 'eng',
        'phase': 'progress',
        'done': 204800,
        'total': 409600,
      });
      expect(e.isEng, isTrue);
      expect(e.phase, 'progress');
      expect(e.done, 204800);
      expect(e.total, 409600);
    });

    test('缺字段给安全默认值，非 Map 视为错误事件', () {
      final ResourceEvent e = ResourceEvent.parse(<String, Object>{
        'kind': 'eng',
      });
      expect(e.phase, 'error');
      expect(e.done, 0);
      expect(ResourceEvent.parse(42).phase, 'error');
    });
  });

  testWidgets('页面渲染：键盘 Tab 有布局卡，词库 Tab 有下载与清空卡',
      (WidgetTester tester) async {
    await _pumpPage(tester);

    // 默认在「键盘」Tab
    expect(find.text('键盘布局'), findsOneWidget);
    expect(find.text('英文候选'), findsNothing);

    await _openDictTab(tester);
    expect(find.text('英文候选'), findsOneWidget);
    expect(find.text('用户词库'), findsOneWidget);
    expect(find.text('英文词库：未安装'), findsOneWidget);
    expect(find.text('/data/data/com.dapeng.ime/files'), findsOneWidget);
  });

  testWidgets('切换布局会写回原生侧', (WidgetTester tester) async {
    final _FakeBridge bridge = await _pumpPage(tester);

    await tester.tap(find.text('9 键九宫格（拼音九键）'));
    await tester.pumpAndSettle();

    expect(bridge.calls, contains('setLayoutMode:1'));
    expect(bridge.layoutMode, 1);
  });

  testWidgets('下载英文词库：进度事件驱动状态，完成后变已安装',
      (WidgetTester tester) async {
    final _FakeBridge bridge = await _pumpPage(tester);
    await _openDictTab(tester);

    await tester.tap(
        find.widgetWithText(FilledButton, '下载英文词库（约 399KB）'));
    // 下载中且 total 未知时进度条是不确定模式，会一直排帧，
    // pumpAndSettle 会挂死；这里只 pump 几帧等状态落树。
    await tester.pump();
    await tester.pump();
    expect(bridge.calls, contains('downloadEng'));
    expect(find.text('正在下载'), findsOneWidget);

    bridge.controller.add(const ResourceEvent(
      kind: 'eng',
      phase: 'progress',
      done: 204800,
      total: 409600,
    ));
    // total 已知后进度条变确定值、动画会停，这时才能 settle。
    await tester.pumpAndSettle();
    expect(find.textContaining('下载中 50%'), findsOneWidget);
    expect(find.textContaining('200KB'), findsOneWidget);

    bridge.eng = const DownloadableStatus(
        installed: true, bytes: 409600, downloading: false);
    bridge.controller.add(const ResourceEvent(kind: 'eng', phase: 'ready'));
    // ready 事件会触发状态重拉（rootBundle 真实 IO），先让真实事件循环跑一会儿
    await tester.runAsync(
        () => Future<void>.delayed(const Duration(milliseconds: 50)));
    await tester.pumpAndSettle();

    expect(find.text('英文词库：已安装（400KB）'), findsOneWidget);
    expect(
        find.text('英文词库已安装并启用，词就会进候选；不想要随时取消勾选'),
        findsOneWidget);
    expect(find.widgetWithText(OutlinedButton, '删除英文词库'), findsOneWidget);
    /* 英文词库现在也有启用勾选框（默认启用） */
    expect(find.text('已启用：英文词进候选'), findsOneWidget);
  });

  testWidgets('下载失败：错误事件弹提示并回到可重试状态',
      (WidgetTester tester) async {
    final _FakeBridge bridge = await _pumpPage(tester);
    await _openDictTab(tester);

    await tester.tap(
        find.widgetWithText(FilledButton, '下载英文词库（约 399KB）'));
    // 同上：不确定进度条期间不能 pumpAndSettle。
    await tester.pump();
    await tester.pump();
    expect(bridge.calls, contains('downloadEng'));

    bridge.controller.add(const ResourceEvent(
      kind: 'eng',
      phase: 'error',
      message: '网络不通',
    ));
    // 错误事件把状态刷回「未安装」，状态重拉走真实 IO，先让事件循环跑一会儿；
    // 进度条退场后才能 settle。
    await tester.runAsync(
        () => Future<void>.delayed(const Duration(milliseconds: 50)));
    await tester.pumpAndSettle();

    expect(find.textContaining('下载失败：网络不通'), findsOneWidget);
    expect(find.text('英文词库：未安装'), findsOneWidget);
  });

  testWidgets('清空用户词库要走确认对话框', (WidgetTester tester) async {
    final _FakeBridge bridge = await _pumpPage(tester);
    await _openDictTab(tester);

    await tester.tap(find.widgetWithText(FilledButton, '清空用户词库'));
    await tester.pumpAndSettle();
    expect(
        find.textContaining('确定要删除所有学习到的词频和自定义词吗？'),
        findsOneWidget);
    expect(bridge.calls, isEmpty);

    await tester.tap(find.widgetWithText(FilledButton, '清空'));
    await tester.pumpAndSettle();
    expect(bridge.calls, contains('clearUserDict'));
    expect(find.textContaining('已清空用户词库'), findsOneWidget);
  });

  testWidgets('删除英文词库：取消不调原生，确认才删', (WidgetTester tester) async {
    final _FakeBridge bridge = _FakeBridge();
    bridge.eng = const DownloadableStatus(
        installed: true, bytes: 409600, downloading: false);
    await _pumpPage(tester, bridge: bridge);
    await _openDictTab(tester);

    expect(find.text('英文词库：已安装（400KB）'), findsOneWidget);
    await tester.tap(find.widgetWithText(OutlinedButton, '删除英文词库'));
    await tester.pumpAndSettle();
    expect(
        find.text('删除后英文词不再进候选，中文输入不受影响；\n随时可以在这里重新下载。'),
        findsOneWidget);

    await tester.tap(find.text('取消'));
    await tester.pumpAndSettle();
    expect(bridge.calls, isEmpty, reason: '取消就不该碰原生侧');

    await tester.tap(find.widgetWithText(OutlinedButton, '删除英文词库'));
    await tester.pumpAndSettle();
    await tester.tap(find.widgetWithText(FilledButton, '删除'));
    // 确认删除后会重拉状态（rootBundle 真实 IO），toast 在重拉之后才弹
    await tester.runAsync(
        () => Future<void>.delayed(const Duration(milliseconds: 50)));
    await tester.pumpAndSettle();
    expect(bridge.calls, contains('removeEng'));
    expect(find.text('已删除英文词库'), findsOneWidget);
  });
}
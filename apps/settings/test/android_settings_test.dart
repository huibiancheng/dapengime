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
  DownloadableStatus voice = const DownloadableStatus(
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
  Future<DownloadableStatus> getVoiceStatus() async => voice;

  @override
  Future<void> downloadEng() async => calls.add('downloadEng');

  @override
  Future<void> removeEng() async => calls.add('removeEng');

  @override
  Future<void> downloadVoice() async => calls.add('downloadVoice');

  @override
  Future<void> removeVoice() async => calls.add('removeVoice');

  @override
  Future<void> clearUserDict() async => calls.add('clearUserDict');

  @override
  Future<String?> getSandboxDir() async => '/data/data/com.dapeng.ime/files';

  @override
  Stream<ResourceEvent> events() => controller.stream;
}

Future<_FakeBridge> _pumpPage(WidgetTester tester, {_FakeBridge? bridge}) async {
  // 四张卡片比默认 800x600 高，放大测试画布，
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
        'kind': 'voice',
      });
      expect(e.phase, 'error');
      expect(e.done, 0);
      expect(ResourceEvent.parse(42).phase, 'error');
    });
  });

  testWidgets('页面渲染：四个区块都在，初始状态是未安装', (WidgetTester tester) async {
    await _pumpPage(tester);

    expect(find.text('键盘布局'), findsOneWidget);
    expect(find.text('英文候选'), findsOneWidget);
    expect(find.text('语音输入'), findsOneWidget);
    expect(find.text('用户词库'), findsOneWidget);
    expect(find.text('英文词库：未安装'), findsOneWidget);
    expect(find.text('语音包：未安装'), findsOneWidget);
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

    await tester.tap(
        find.widgetWithText(FilledButton, '下载英文词库（约 400KB）'));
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
    await tester.pumpAndSettle();

    expect(find.text('英文词库：已安装（400KB）'), findsOneWidget);
    expect(find.text('英文词库已安装，下一次输入英文词就会进候选'),
        findsOneWidget);
    expect(find.widgetWithText(OutlinedButton, '删除英文词库'), findsOneWidget);
  });

  testWidgets('下载失败：错误事件弹提示并回到可重试状态',
      (WidgetTester tester) async {
    final _FakeBridge bridge = await _pumpPage(tester);

    await tester.tap(
        find.widgetWithText(FilledButton, '下载语音包（约 30MB）'));
    // 同上：不确定进度条期间不能 pumpAndSettle。
    await tester.pump();
    await tester.pump();
    expect(bridge.calls, contains('downloadVoice'));

    bridge.controller.add(const ResourceEvent(
      kind: 'voice',
      phase: 'error',
      message: '网络不通',
    ));
    // 错误事件把状态刷回「未安装」，进度条退场后才能 settle。
    await tester.pumpAndSettle();

    expect(find.textContaining('下载失败：网络不通'), findsOneWidget);
    expect(find.text('语音包：未安装'), findsOneWidget);
  });

  testWidgets('清空用户词库要走确认对话框', (WidgetTester tester) async {
    final _FakeBridge bridge = await _pumpPage(tester);

    await tester.tap(find.widgetWithText(FilledButton, '清空用户词库'));
    await tester.pumpAndSettle();
    expect(find.text('确定要删除所有学习到的词频和自定义词吗？'), findsOneWidget);
    expect(bridge.calls, isEmpty);

    await tester.tap(find.widgetWithText(FilledButton, '清空'));
    await tester.pumpAndSettle();
    expect(bridge.calls, contains('clearUserDict'));
    expect(find.text('已清空用户词库'), findsOneWidget);
  });

  testWidgets('删除语音包：取消不调原生，确认才删', (WidgetTester tester) async {
    final _FakeBridge bridge = _FakeBridge();
    bridge.voice = const DownloadableStatus(
        installed: true, bytes: 31457280, downloading: false);
    await _pumpPage(tester, bridge: bridge);

    expect(find.text('语音包：已安装（30.0MB）'), findsOneWidget);
    await tester.tap(find.widgetWithText(OutlinedButton, '删除语音包'));
    await tester.pumpAndSettle();
    expect(find.text('删除后语音输入暂时不可用，下次长按空格会重新下载。'),
        findsOneWidget);

    await tester.tap(find.text('取消'));
    await tester.pumpAndSettle();
    expect(bridge.calls, isEmpty, reason: '取消就不该碰原生侧');

    await tester.tap(find.widgetWithText(OutlinedButton, '删除语音包'));
    await tester.pumpAndSettle();
    await tester.tap(find.widgetWithText(FilledButton, '删除'));
    await tester.pumpAndSettle();
    expect(bridge.calls, contains('removeVoice'));
    expect(find.text('已删除语音包'), findsOneWidget);
  });
}
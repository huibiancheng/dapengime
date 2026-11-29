import 'package:dapeng_settings/src/config.dart';
import 'package:dapeng_settings/src/config_store.dart';
import 'package:dapeng_settings/src/pages/settings_page.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';

Future<MemoryConfigRepository> _pumpPage(
  WidgetTester tester, {
  ImeConfig initial = const ImeConfig(),
}) async {
  // 三张卡片加起来比默认 800x600 高，放大测试画布，
  // 免得 ListView 把下面的卡片判成 offstage 导致 finder 找不到。
  tester.view.physicalSize = const Size(1000, 1000);
  tester.view.devicePixelRatio = 1.0;
  addTearDown(tester.view.reset);

  final MemoryConfigRepository repo = MemoryConfigRepository(initial);
  await tester.pumpWidget(
    MaterialApp(home: SettingsPage(repositoryOverride: repo)),
  );
  await tester.pumpAndSettle();
  return repo;
}

void main() {
  testWidgets('设置页能正常渲染，三张卡片都在', (WidgetTester tester) async {
    await _pumpPage(tester);

    expect(find.text('候选词'), findsOneWidget);
    expect(find.text('翻页键'), findsOneWidget);
    expect(find.text('配置文件'), findsOneWidget);
    expect(find.text('配置已是最新'), findsOneWidget);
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

// 一次性脚本：把设置页真实渲染成 PNG，用于文档和设计确认。
// 用法：flutter test --update-goldens test/_preview_test.dart
import 'dart:io';

import 'package:dapeng_settings/src/config_store.dart';
import 'package:dapeng_settings/src/pages/settings_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';

Future<void> _loadCjkFont() async {
  final Uint8List bytes = File(r'C:\Windows\Fonts\Deng.ttf').readAsBytesSync();
  final FontLoader loader = FontLoader('CJK')
    ..addFont(Future<ByteData>.value(ByteData.sublistView(bytes)));
  await loader.load();
}

Widget _wrap({required bool dark}) {
  final ColorScheme scheme = ColorScheme.fromSeed(
    seedColor: const Color(0xFF2F6FEB),
    brightness: dark ? Brightness.dark : Brightness.light,
  );
  return MaterialApp(
    debugShowCheckedModeBanner: false,
    theme: ThemeData(
      useMaterial3: true,
      colorScheme: scheme,
      fontFamily: 'CJK',
      appBarTheme: AppBarTheme(
        backgroundColor: scheme.surface,
        surfaceTintColor: Colors.transparent,
        elevation: 0,
        centerTitle: false,
      ),
    ),
    home: SettingsPage(repositoryOverride: MemoryConfigRepository()),
  );
}

void main() {
  testWidgets('preview light', (WidgetTester tester) async {
    await _loadCjkFont();
    tester.view.physicalSize = const Size(880, 1120);
    tester.view.devicePixelRatio = 1.0;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(_wrap(dark: false));
    await tester.pumpAndSettle();
    await expectLater(
      find.byType(MaterialApp),
      matchesGoldenFile('../doc/preview_light.png'),
    );
  });

  testWidgets('preview dark', (WidgetTester tester) async {
    await _loadCjkFont();
    tester.view.physicalSize = const Size(880, 1120);
    tester.view.devicePixelRatio = 1.0;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(_wrap(dark: true));
    await tester.pumpAndSettle();
    await expectLater(
      find.byType(MaterialApp),
      matchesGoldenFile('../doc/preview_dark.png'),
    );
  });
}

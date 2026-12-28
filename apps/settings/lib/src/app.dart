import 'package:material_ui/material_ui.dart';

import 'pages/settings_page.dart';

class DapengSettingsApp extends StatelessWidget {
  const DapengSettingsApp({super.key, this.home = const SettingsPage()});

  /// 首页。桌面端默认跨平台的 SettingsPage；
  /// 安卓嵌入模式（embedded.dart）传走 MethodChannel 的 AndroidSettingsPage。
  final Widget home;

  static const Color _seed = Color(0xFF2F6FEB);

  @override
  Widget build(BuildContext context) {
    ThemeData buildTheme(Brightness brightness) {
      final ColorScheme scheme = ColorScheme.fromSeed(
        seedColor: _seed,
        brightness: brightness,
      );
      return ThemeData(
        useMaterial3: true,
        colorScheme: scheme,
        visualDensity: VisualDensity.standard,
        appBarTheme: AppBarTheme(
          backgroundColor: scheme.surface,
          surfaceTintColor: Colors.transparent,
          elevation: 0,
          centerTitle: false,
        ),
      );
    }

    return MaterialApp(
      title: '大鹏输入法 · 设置',
      debugShowCheckedModeBanner: false,
      theme: buildTheme(Brightness.light),
      darkTheme: buildTheme(Brightness.dark),
      home: home,
    );
  }
}

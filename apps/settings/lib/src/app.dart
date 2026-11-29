import 'package:material_ui/material_ui.dart';

import 'pages/settings_page.dart';

class DapengSettingsApp extends StatelessWidget {
  const DapengSettingsApp({super.key});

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
      home: const SettingsPage(),
    );
  }
}

import 'package:material_ui/material_ui.dart';

import 'src/app.dart';
import 'src/pages/android_settings_page.dart';

/// 安卓嵌入入口：IME 的 SettingsActivity（add-to-app）加载本模块时走这里。
/// 桌面端仍从 lib/main.dart 启动，首页是跨平台的 SettingsPage；
/// 安卓端首页换成走 MethodChannel 的 AndroidSettingsPage。
void embeddedMain() {
  runApp(const DapengSettingsApp(home: AndroidSettingsPage()));
}
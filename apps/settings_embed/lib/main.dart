// 安卓宿主（IME 的 SettingsActivity）加载本模块时的入口。
// 设置页 UI 全部在 apps/settings 包里（与桌面端共用一份 Dart 代码），
// 这里只负责转调它的嵌入入口，不在壳里写任何 UI。
import 'package:dapeng_settings/embedded.dart';

void main() => embeddedMain();
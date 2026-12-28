import 'package:flutter/services.dart';

/// 安卓宿主桥：IME 的 SettingsActivity 用 add-to-app 方式加载 Flutter 设置页。
///
/// 词库下载/校验/启用清单全在 Dart 侧的 [FileDictBackend] 里 JSON 驱动完成
/// （与桌面共用一套实现），原生桥只剩三件原生能力：键盘布局、清空用户词库
/// （IME 服务同进程真清内存）、沙盒目录（词库落盘位置）。
///
/// 通道名与方法名和 Java 侧 SettingsActivity 一一对应，改这里必须同步改那边。
class AndroidNativeBridge {
  AndroidNativeBridge({MethodChannel? methodChannel})
      : _methods = methodChannel ?? const MethodChannel(methodChannelName);

  static const String methodChannelName = 'dapeng_settings/native';

  final MethodChannel _methods;

  /// 键盘布局：0=26 键全键盘，1=九宫格，2=声韵双拼（与 Java KeyboardLayout 一致）。
  Future<int> getLayoutMode() async {
    final int? mode = await _methods.invokeMethod<int>('getLayoutMode');
    return mode ?? 0;
  }

  Future<void> setLayoutMode(int mode) =>
      _methods.invokeMethod<void>('setLayoutMode', mode);

  /// 清空用户词库：原生侧删 user.txt/user.dat 并通知 IME 服务真清内存。
  Future<void> clearUserDict() =>
      _methods.invokeMethod<void>('clearUserDict');

  /// 输入法沙盒目录（getFilesDir）。词库落在它的 ime/ 子目录，
  /// 是 core 的 data_dirs 之一，eng.bin / pro_*.txt / enabled.txt 都放这里。
  Future<String?> getSandboxDir() =>
      _methods.invokeMethod<String>('getSandboxDir');
}

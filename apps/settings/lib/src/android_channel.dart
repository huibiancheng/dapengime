import 'package:flutter/services.dart';

/// 安卓宿主桥：IME 的 SettingsActivity 用 add-to-app 方式加载 Flutter 设置页，
/// 原生能力（键盘布局、词库/语音包下载、清空词库）全部经 MethodChannel 代理，
/// 下载进度经 EventChannel 推回来。
///
/// 通道名与方法名和 Java 侧 SettingsActivity 一一对应，改这里必须同步改那边。
class AndroidNativeBridge {
  AndroidNativeBridge({
    MethodChannel? methodChannel,
    EventChannel? eventChannel,
  })  : _methods = methodChannel ?? const MethodChannel(methodChannelName),
        _events = eventChannel ?? const EventChannel(eventChannelName);

  static const String methodChannelName = 'dapeng_settings/native';
  static const String eventChannelName = 'dapeng_settings/events';

  final MethodChannel _methods;
  final EventChannel _events;

  /// 键盘布局：0=26 键全键盘，1=九宫格，2=声韵双拼（与 Java KeyboardLayout 一致）。
  Future<int> getLayoutMode() async {
    final int? mode = await _methods.invokeMethod<int>('getLayoutMode');
    return mode ?? 0;
  }

  Future<void> setLayoutMode(int mode) =>
      _methods.invokeMethod<void>('setLayoutMode', mode);

  Future<DownloadableStatus> getEngStatus() => _status('getEngStatus');

  Future<DownloadableStatus> getVoiceStatus() => _status('getVoiceStatus');

  Future<DownloadableStatus> _status(String method) async {
    final Map<Object?, Object?>? raw =
        await _methods.invokeMethod<Map<Object?, Object?>>(method);
    if (raw == null) return DownloadableStatus.unknown;
    return DownloadableStatus(
      installed: raw['installed'] == true,
      bytes: raw['bytes'] is int ? raw['bytes'] as int : 0,
      downloading: raw['downloading'] == true,
    );
  }

  Future<void> downloadEng() => _methods.invokeMethod<void>('downloadEng');

  Future<void> removeEng() => _methods.invokeMethod<void>('removeEng');

  Future<void> downloadVoice() =>
      _methods.invokeMethod<void>('downloadVoice');

  Future<void> removeVoice() => _methods.invokeMethod<void>('removeVoice');

  Future<void> clearUserDict() =>
      _methods.invokeMethod<void>('clearUserDict');

  /// 输入法沙盒目录（getFilesDir），清空词库删的就是这里的 user.txt/user.dat。
  Future<String?> getSandboxDir() =>
      _methods.invokeMethod<String>('getSandboxDir');

  /// 下载进度事件流；宿主在 eng/voice 下载期间推送。
  Stream<ResourceEvent> events() =>
      _events.receiveBroadcastStream().map(ResourceEvent.parse);
}

/// 一个可按需下载的资源（英文词库 / 语音包）的宿主侧状态。
class DownloadableStatus {
  const DownloadableStatus({
    required this.installed,
    required this.bytes,
    required this.downloading,
  });

  final bool installed;
  final int bytes;
  final bool downloading;

  static const DownloadableStatus unknown =
      DownloadableStatus(installed: false, bytes: 0, downloading: false);
}

/// 宿主推回来的下载事件：phase 为 progress / ready / error。
class ResourceEvent {
  const ResourceEvent({
    required this.kind,
    required this.phase,
    this.done = 0,
    this.total = 0,
    this.message,
  });

  /// 'eng' 或 'voice'。
  final String kind;
  final String phase;
  final int done;
  final int total;
  final String? message;

  bool get isEng => kind == 'eng';

  bool get isVoice => kind == 'voice';

  /// 平台通道过来的事件按 `Map<Object?, Object?>` 解析，字段缺失时给安全默认值。
  static ResourceEvent parse(Object? raw) {
    if (raw is Map) {
      return ResourceEvent(
        kind: raw['kind'] is String ? raw['kind'] as String : '',
        phase: raw['phase'] is String ? raw['phase'] as String : 'error',
        done: raw['done'] is int ? raw['done'] as int : 0,
        total: raw['total'] is int ? raw['total'] as int : 0,
        message: raw['message'] is String ? raw['message'] as String : null,
      );
    }
    return const ResourceEvent(kind: '', phase: 'error', message: '事件格式不对');
  }
}
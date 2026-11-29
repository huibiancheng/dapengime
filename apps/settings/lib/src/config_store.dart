import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart';

import 'config.dart';

/// 配置文件位置。桌面端按 `core/src/ime_config.cpp` 的同一套规则推导，
/// 保证设置页写出的 config.json 就是输入法读的那一份。
class ConfigLocation {
  const ConfigLocation({
    required this.directory,
    required this.file,
    required this.note,
  });

  final String directory;
  final File file;

  /// 给界面看的一句说明（为什么是这个目录）
  final String note;
}

/// 允许构建时指定数据目录，移动端用得上：
///   flutter build apk --dart-define=DAPENG_DATA_DIR=/data/data/cn.dapeng/files
/// 桌面端一般不用，走下面的平台规则即可。
const String kDataDirOverride =
    String.fromEnvironment('DAPENG_DATA_DIR', defaultValue: '');

/// 与 C++ 保持一致的目录规则：
///   Windows : %LOCALAPPDATA%\DapengIme
///   macOS   : $HOME/Library/Application Support/dapengime
///   Linux   : $XDG_DATA_HOME/dapengime 或 ~/.local/share/dapengime
Future<ConfigLocation> resolveConfigLocation() async {
  if (kIsWeb) {
    throw UnsupportedError('设置页不支持 Web 平台');
  }

  if (kDataDirOverride.isNotEmpty) {
    final String dir = kDataDirOverride;
    return ConfigLocation(
      directory: dir,
      file: File('$dir/config.json'),
      note: '由 --dart-define=DAPENG_DATA_DIR 指定',
    );
  }

  final String os = Platform.operatingSystem;

  if (os == 'android' || os == 'ios') {
    // 移动端沙盒路径必须由系统 API 拿到，Dart 层没有免插件的办法。
    // 等对应平台的输入法接入层接进来后，用 DAPENG_DATA_DIR 传沙盒目录即可。
    throw UnsupportedError(
      '移动端请用 --dart-define=DAPENG_DATA_DIR=<应用沙盒目录> 指定配置目录',
    );
  }

  if (os == 'windows') {
    final String? base = Platform.environment['LOCALAPPDATA'];
    if (base == null || base.isEmpty) {
      throw StateError('找不到 LOCALAPPDATA 环境变量');
    }
    final String dir = '$base\\DapengIme';
    return ConfigLocation(
      directory: dir,
      file: File('$dir\\config.json'),
      note: '与用户词库放在同一目录（%LOCALAPPDATA%）',
    );
  }

  final String home = Platform.environment['HOME'] ?? '';

  if (os == 'macos') {
    if (home.isEmpty) throw StateError('找不到 HOME 环境变量');
    final String dir = '$home/Library/Application Support/dapengime';
    return ConfigLocation(
      directory: dir,
      file: File('$dir/config.json'),
      note: 'macOS 应用支持目录',
    );
  }

  final String? xdg = Platform.environment['XDG_DATA_HOME'];
  if (xdg != null && xdg.isNotEmpty) {
    final String dir = '$xdg/dapengime';
    return ConfigLocation(
      directory: dir,
      file: File('$dir/config.json'),
      note: '遵循 XDG_DATA_HOME',
    );
  }
  if (home.isEmpty) throw StateError('找不到 HOME 环境变量');
  final String dir = '$home/.local/share/dapengime';
  return ConfigLocation(
    directory: dir,
    file: File('$dir/config.json'),
    note: '遵循 XDG 默认路径',
  );
}

/// 配置读写接口。桌面/移动端用 [ConfigStore] 落盘；
/// 组件测试用 [MemoryConfigRepository]，避免在 FakeAsync 里做真实文件 IO。
abstract class ConfigRepository {
  ConfigLocation get location;

  Future<ImeConfig> load();

  Future<void> save(ImeConfig config);
}

/// 读写 config.json。坏文件/缺失一律回落到默认值，不弹错。
class ConfigStore implements ConfigRepository {
  ConfigStore(this.location);

  @override
  final ConfigLocation location;

  @override
  Future<ImeConfig> load() async {
    try {
      if (!await location.file.exists()) return const ImeConfig();
      final String text = await location.file.readAsString();
      if (text.trim().isEmpty) return const ImeConfig();
      final Object? data = jsonDecode(text);
      if (data is! Map<String, Object?>) return const ImeConfig();
      return ImeConfig.fromJson(data);
    } catch (_) {
      return const ImeConfig();
    }
  }

  @override
  Future<void> save(ImeConfig config) async {
    await location.file.parent.create(recursive: true);
    const JsonEncoder encoder = JsonEncoder.withIndent('  ');
    await location.file.writeAsString(
      '${encoder.convert(config.toJson())}\n',
      flush: true,
    );
  }
}

/// 只在内存里存一份，供组件测试使用。
class MemoryConfigRepository implements ConfigRepository {
  MemoryConfigRepository([this._config = const ImeConfig()]);

  ImeConfig _config;

  ImeConfig get value => _config;

  @override
  ConfigLocation get location => ConfigLocation(
        directory: '/memory',
        file: File('/memory/config.json'),
        note: '内存中的测试数据',
      );

  @override
  Future<ImeConfig> load() async => _config;

  @override
  Future<void> save(ImeConfig config) async => _config = config;
}

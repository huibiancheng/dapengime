import 'dart:async';
import 'dart:io';

import 'package:crypto/crypto.dart';
import 'package:flutter/foundation.dart';

import 'dict_manifest.dart';

/// 下载/安装事件：phase 为 progress / ready / error，kind 是词库 id。
/// 与安卓原生侧 EventChannel 推回的事件同一套字段口径。
class DictEvent {
  const DictEvent({
    required this.kind,
    required this.phase,
    this.done = 0,
    this.total = 0,
    this.message,
  });

  final String kind;
  final String phase;
  final int done;
  final int total;
  final String? message;
}

/// 一个词库条目的当前状态（UI 直接渲染这个）。
class DictItemState {
  const DictItemState({
    required this.entry,
    required this.installed,
    this.bytes = 0,
    this.downloading = false,
    this.done = 0,
    this.total = 0,
    this.enabled = true,
  });

  final DictEntry entry;
  final bool installed;
  final int bytes;
  final bool downloading;
  final int done;
  final int total;

  /// 是否处于「启用」状态（仅专业词库有意义：已下载且勾选了才进候选）。
  /// 英文词库恒 true（没有开关，装了就用）。
  final bool enabled;

  DictItemState copyWith({
    bool? installed,
    int? bytes,
    bool? downloading,
    int? done,
    int? total,
    bool? enabled,
  }) {
    return DictItemState(
      entry: entry,
      installed: installed ?? this.installed,
      bytes: bytes ?? this.bytes,
      downloading: downloading ?? this.downloading,
      done: done ?? this.done,
      total: total ?? this.total,
      enabled: enabled ?? this.enabled,
    );
  }
}

/// 词库后端抽象：全平台统一走文件 + HTTP 的 [FileDictBackend]（读内置
/// dicts.json 清单，每个词库一个 [DictEntry] 实例，按下载状态加载）。
/// 桌面与安卓共用同一实现；安卓只在「清空用户词库」上注入原生钩子
/// （真正清内存）。共享的词典卡片只认这个接口。
abstract class DictBackend {
  /// 数据目录（config.json 所在目录；安卓是 IME 沙盒目录）。
  String get dataDir;

  /// 当前所有可展示条目的状态。
  Future<List<DictItemState>> statuses();

  /// 下载进度事件流。
  Stream<DictEvent> events();

  Future<void> download(DictEntry entry);

  Future<void> remove(DictEntry entry);

  /// 切换词库的启用状态（英文词库与专业词库都走这里）：引擎只加载
  /// pro/enabled.txt 里列出的词库（清单不存在 = 全启用）。勾选/取消
  /// 勾选即时生效，不用重启输入法。
  Future<void> setEnabledDict(String id, bool enabled);

  /// 清空用户词库（学习到的词频/自造词）。
  Future<void> clearUserDict();

  void dispose() {}
}

/// 直连不通时按顺序换的镜像前缀（桌面与安卓共用，全平台一致）。
const List<String> kDictMirrorPrefixes = <String>[
  'https://gh-proxy.com/',
  'https://ghfast.top/',
  'https://ghproxy.net/',
];

/// 通用词库后端（桌面 + 安卓共用）：纯 dart:io + HttpClient，不依赖原生插件。
/// 读内置 dicts.json 清单，每个可下载词库对应一个 [DictEntry] 实例；
/// 下载/校验/启用清单全部 JSON 驱动，新增词库只改清单、不改代码。
///
/// - 下载：直连 GitHub，失败依次换镜像；落盘前核对大小与 sha256，
///   校验不过整份作废，不会留半截文件给引擎读。
/// - 状态：文件在且大小与清单一致 = 已安装（sha256 下载时已校验）。
/// - 清空用户词库：默认删 user*.txt / user*.dat / bigram.txt，再写
///   .clear-user 标记（引擎焦点切回时真正清内存）。安卓传入
///   [clearUserDictOverride] 改走原生通道（IME 服务同进程真清内存）。
class FileDictBackend implements DictBackend {
  FileDictBackend(this.dataDir, {Future<void> Function()? clearUserDict})
      : _clearUserDictOverride = clearUserDict;

  @override
  final String dataDir;

  /// 安卓注入：清空用户词库改走原生（真清内存）。为 null 时用下面的
  /// 文件删除 + .clear-user 标记（桌面 ibus/Windows 的口径）。
  final Future<void> Function()? _clearUserDictOverride;

  final StreamController<DictEvent> _events =
      StreamController<DictEvent>.broadcast();

  @override
  Stream<DictEvent> events() => _events.stream;

  File _targetFile(DictEntry entry) =>
      File('$dataDir/${entry.targetName}');

  File get _enabledFile => File('$dataDir/pro/enabled.txt');

  /// 读启用清单：null = 文件不存在（全启用默认）；否则是列出的 id 集合
  /// （空集合 = 一个都没勾，什么都不加载）。
  Future<Set<String>?> _readEnabledList() async {
    try {
      final File f = _enabledFile;
      if (!await f.exists()) return null;
      final List<String> lines = await f.readAsLines();
      return lines
          .map((String l) => l.trim())
          .where((String l) => l.isNotEmpty && !l.startsWith('#'))
          .toSet();
    } catch (_) {
      return null;
    }
  }

  @override
  Future<List<DictItemState>> statuses() async {
    final List<DictEntry> entries = await DictEntry.loadFromAssets();
    final Set<String>? enabledList = await _readEnabledList();
    final List<DictItemState> out = <DictItemState>[];
    for (final DictEntry entry in entries) {
      if (!entry.available) continue;
      bool installed = false;
      int bytes = 0;
      try {
        final File f = _targetFile(entry);
        if (await f.exists()) {
          bytes = await f.length();
          installed = bytes == entry.size;
        }
      } catch (_) {
        // 读不到状态就当未安装，不弹窗
      }
      out.add(DictItemState(
        entry: entry,
        installed: installed,
        bytes: bytes,
        // 清单不存在 = 全启用（默认）；存在 = 只有列出的启用。
        // 英文词库和专业词库统一走这套开关。
        enabled: enabledList == null || enabledList.contains(entry.id),
      ));
    }
    return out;
  }

  /// 下载成功后把 id 补进启用清单（清单不存在就不管——默认全启用）。
  Future<void> _addToEnabledList(String id) async {
    final Set<String>? cur = await _readEnabledList();
    if (cur == null) return;
    if (cur.contains(id)) return;
    cur.add(id);
    await _enabledFile.writeAsString(
      cur.isEmpty ? '' : '${cur.join('\n')}\n',
      flush: true,
    );
  }

  @override
  Future<void> setEnabledDict(String id, bool enabled) async {
    // 清单不存在时先物化成「当前已安装词库全启用」，
    // 再在这份基础上加/删——和引擎的反序扫描口径一致。
    Set<String>? cur = await _readEnabledList();
    if (cur == null) {
      cur = <String>{};
      for (final DictItemState s in await statuses()) {
        if (s.installed) cur.add(s.entry.id);
      }
    }
    if (enabled) {
      cur.add(id);
    } else {
      cur.remove(id);
    }
    final File f = _enabledFile;
    await f.parent.create(recursive: true);
    // 空集合写空文件：引擎视为「一个都没勾」，全部停用。
    await f.writeAsString(
      cur.isEmpty ? '' : '${cur.join('\n')}\n',
      flush: true,
    );
  }

  @override
  Future<void> download(DictEntry entry) async {
    final List<String> urls = <String>[
      entry.url,
      for (final String mirror in kDictMirrorPrefixes) mirror + entry.url,
    ];
    final File target = _targetFile(entry);
    final File tmp = File('$dataDir/${entry.targetName}.download');
    await target.parent.create(recursive: true);

    Object? lastError;
    for (final String url in urls) {
      try {
        await _downloadTo(entry, url, tmp);
        // 校验：大小 + sha256，不过就整份作废换下一个源
        final int size = await tmp.length();
        if (size != entry.size) {
          throw _DictException('大小不符（期望 ${entry.size} 字节）');
        }
        final String sha = sha256.convert(await tmp.readAsBytes()).toString();
        if (sha != entry.sha256) {
          throw const _DictException('sha256 校验失败');
        }
        await tmp.rename(target.path);
        // 清单已存在时把新词库加进启用列表：下载本身就代表用户想用，
        // 不该出现"下载了却因为清单里没列而停用"的怪事。
        await _addToEnabledList(entry.id);
        _emit(DictEvent(kind: entry.id, phase: 'ready'));
        return;
      } catch (error) {
        lastError = error;
        try {
          if (await tmp.exists()) await tmp.delete();
        } catch (_) {}
      }
    }
    _emit(DictEvent(
      kind: entry.id,
      phase: 'error',
      message: '$lastError',
    ));
    throw _describe(lastError);
  }

  Future<void> _downloadTo(DictEntry entry, String url, File tmp) async {
    final HttpClient client = HttpClient()
      ..connectionTimeout = const Duration(seconds: 10);
    try {
      final Uri uri = Uri.parse(url);
      final HttpClientRequest request = await client.getUrl(uri);
      final HttpClientResponse response =
          await request.close().timeout(const Duration(seconds: 20));
      if (response.statusCode != 200) {
        throw _DictException('HTTP ${response.statusCode}');
      }
      final int total = response.contentLength;
      final IOSink sink = tmp.openWrite();
      int done = 0;
      try {
        await for (final List<int> chunk in response) {
          sink.add(chunk);
          done += chunk.length;
          _emit(DictEvent(
            kind: entry.id,
            phase: 'progress',
            done: done,
            total: total < 0 ? 0 : total,
          ));
        }
      } finally {
        await sink.close();
      }
      if (done == 0) throw const _DictException('空文件');
    } finally {
      client.close(force: true);
    }
  }

  @override
  Future<void> remove(DictEntry entry) async {
    final File target = _targetFile(entry);
    if (await target.exists()) await target.delete();
    _emit(DictEvent(kind: entry.id, phase: 'ready'));
  }

  @override
  Future<void> clearUserDict() async {
    // 安卓注入原生钩子：IME 服务同进程真清内存，文件删除交给原生侧。
    if (_clearUserDictOverride != null) {
      await _clearUserDictOverride();
      return;
    }
    // 学习数据可能落在两个目录：设置页用的配置目录（XDG 规则）与
    // ibus 引擎固定用的 ~/.local/share/dapengime（XDG 被设置时二者不同）。
    final Set<String> dirs = <String>{dataDir};
    if (!kIsWeb && Platform.isLinux) {
      final String? home = Platform.environment['HOME'];
      if (home != null && home.isNotEmpty) {
        dirs.add('$home/.local/share/dapengime');
      }
    }
    for (final String dir in dirs) {
      try {
        final Directory d = Directory(dir);
        if (!await d.exists()) continue;
        await for (final FileSystemEntity e in d.list()) {
          final String name = e.path.split(Platform.pathSeparator).last;
          final bool isUserData = (name.startsWith('user') &&
                  (name.endsWith('.txt') || name.endsWith('.dat'))) ||
              name == 'bigram.txt';
          if (isUserData) {
            try {
              await e.delete();
            } catch (_) {}
          }
        }
      } catch (_) {}
    }
    // 标记文件写在配置目录：引擎 reloadConfig 时在这里找
    try {
      final File marker = File('$dataDir/.clear-user');
      await marker.create(recursive: true);
      await marker.writeAsString('', flush: true);
    } catch (_) {}
  }

  void _emit(DictEvent event) {
    if (_events.hasListener) _events.add(event);
  }

  String _describe(Object? error) {
    if (error is _DictException) return error.message;
    return '$error';
  }

  @override
  void dispose() {
    _events.close();
  }
}

class _DictException implements Exception {
  const _DictException(this.message);
  final String message;
  @override
  String toString() => message;
}


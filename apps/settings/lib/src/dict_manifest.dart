import 'dart:convert';

import 'package:flutter/services.dart';

/// 词库清单条目（data/dicts.json 里 role 为 english / pro 的可下载项）。
///
/// 清单同时打包进设置 app 的 assets（tools/build_pro_dicts.py --write-manifest
/// 会同步 data/dicts.json 与 apps/settings/assets/dicts.json），下载前用它
/// 核对大小与 sha256，和安卓原生侧 EngDict 的校验口径一致。
class DictEntry {
  const DictEntry({
    required this.id,
    required this.name,
    required this.url,
    required this.size,
    required this.sha256,
    required this.role,
    required this.targetName,
    this.description = '',
    this.available = true,
  });

  final String id;
  final String name;
  final String url;
  final int size;
  final String sha256;

  /// 'english' / 'pro'
  final String role;

  /// 相对数据目录的落盘路径：英文词库是 `eng.bin`，专业词库是
  /// `pro/pro_<id>.txt`。core 的 ProDicts 扫数据目录下的 pro/ 子目录，
  /// EngIndex 认 eng.bin。
  final String targetName;

  final String description;

  /// false = 本地缺带拼音的源数据，暂不可下载（如 car 汽车词库）。
  final bool available;

  static DictEntry? fromJson(Map<Object?, Object?> json) {
    final Object? role = json['role'];
    if (role != 'english' && role != 'pro') return null;
    final Object? url = json['url'];
    final Object? size = json['size'];
    final Object? sha = json['sha256'];
    if (url is! String || size is! int || sha is! String) return null;
    if (url.isEmpty || size <= 0) return null;

    final Object? id = json['id'];
    final String entryId = id is String ? id : '';
    // 落盘文件名：专业词库放 pro/ 子目录，用清单 url 的 basename；
    // 英文词库固定 eng.bin（core 的约定）。
    final String targetName;
    if (role == 'english') {
      targetName = 'eng.bin';
    } else {
      final int slash = url.lastIndexOf('/');
      final String base = slash >= 0 ? url.substring(slash + 1) : url;
      targetName = 'pro/$base';
    }

    final Object? name = json['name'];
    final Object? desc = json['description'];
    final Object? available = json['available'];
    return DictEntry(
      id: entryId,
      name: name is String ? name : entryId,
      url: url,
      size: size,
      sha256: sha,
      role: role as String,
      targetName: targetName,
      description: desc is String ? desc : '',
      available: available != false,
    );
  }

  /// 从打包资产加载清单，只返回可下载项（english / pro）。
  /// 读不到或解析失败返回空列表——设置页照常渲染，只是没有下载项。
  ///
  /// 结果做进程内缓存：清单是随包资产、运行期不变，缓存一份即可。
  /// 这也绕开了 flutter test 的一个坑——rootBundle 在第二个及以后的
  /// widget test 里加载资产会死锁（首个 test 正常），缓存后只有首次
  /// 真正走 IO。
  static List<DictEntry>? _cache;

  static Future<List<DictEntry>> loadFromAssets() async {
    final List<DictEntry>? cached = _cache;
    if (cached != null) return cached;
    try {
      final String text = await rootBundle.loadString('assets/dicts.json');
      final Object? data = jsonDecode(text);
      if (data is! Map<Object?, Object?>) return const <DictEntry>[];
      final Object? dicts = data['dicts'];
      if (dicts is! List) return const <DictEntry>[];
      final List<DictEntry> out = <DictEntry>[];
      for (final Object? item in dicts) {
        if (item is! Map<Object?, Object?>) continue;
        final DictEntry? entry = fromJson(item);
        if (entry != null) out.add(entry);
      }
      // 只缓存非空结果：资产真缺失时下次再试，不做无意义的永久空缓存
      if (out.isNotEmpty) _cache = out;
      return out;
    } catch (_) {
      return const <DictEntry>[];
    }
  }
}
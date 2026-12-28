import 'package:flutter/foundation.dart' show listEquals;

/// 与 `core/src/ime_config.cpp` 一一对应的配置模型。
///
/// 字段名、取值范围、容错策略都必须和 C++ 侧一致：
/// 越界夹取值而不是报错，字段缺失回落默认，坏文件当默认处理。
class ImeConfig {
  const ImeConfig({
    this.candidatesPerPage = defaultCandidatesPerPage,
    this.pagePrevKeys = defaultPagePrevKeys,
    this.pageNextKeys = defaultPageNextKeys,
  });

  /// 每页候选数。上限 9 是因为只有数字键 1-9 能直选。
  static const int minCandidatesPerPage = 3;
  static const int maxCandidatesPerPage = 9;
  static const int defaultCandidatesPerPage = 9;

  /// 默认翻页键：`-` / `=`，和主流拼音输入法一致。
  static const List<String> defaultPagePrevKeys = <String>['Minus'];
  static const List<String> defaultPageNextKeys = <String>['Equal'];

  final int candidatesPerPage;
  final List<String> pagePrevKeys;
  final List<String> pageNextKeys;

  factory ImeConfig.fromJson(Map<String, Object?> json) {
    return ImeConfig(
      candidatesPerPage: _readCount(json['candidates_per_page']),
      pagePrevKeys: _readKeys(json['page_prev_keys'], defaultPagePrevKeys),
      pageNextKeys: _readKeys(json['page_next_keys'], defaultPageNextKeys),
    );
  }

  Map<String, Object?> toJson() => <String, Object?>{
        'version': 1,
        'candidates_per_page': candidatesPerPage,
        'page_prev_keys': pagePrevKeys,
        'page_next_keys': pageNextKeys,
      };

  ImeConfig copyWith({
    int? candidatesPerPage,
    List<String>? pagePrevKeys,
    List<String>? pageNextKeys,
  }) {
    return ImeConfig(
      candidatesPerPage: candidatesPerPage ?? this.candidatesPerPage,
      pagePrevKeys: pagePrevKeys ?? this.pagePrevKeys,
      pageNextKeys: pageNextKeys ?? this.pageNextKeys,
    );
  }

  static int _readCount(Object? raw) {
    if (raw is num) {
      final int v = raw.round();
      if (v < minCandidatesPerPage) return minCandidatesPerPage;
      if (v > maxCandidatesPerPage) return maxCandidatesPerPage;
      return v;
    }
    if (raw is String) {
      final int? v = int.tryParse(raw.trim());
      if (v != null) return _readCount(v);
    }
    return defaultCandidatesPerPage;
  }

  /// 键名只保留字母数字（和 C++ 的 SanitizeKeyList 一致）。
  /// 空列表回落到默认值，避免"翻页键悄悄失效"。
  static List<String> _readKeys(Object? raw, List<String> fallback) {
    final List<String> input;
    if (raw is String) {
      input = raw.split(',');
    } else if (raw is List) {
      input = raw.whereType<String>().toList();
    } else {
      return fallback;
    }

    final List<String> out = <String>[];
    for (final String item in input) {
      final String cleaned = sanitizeKeyName(item);
      if (cleaned.isNotEmpty && !out.contains(cleaned)) out.add(cleaned);
    }
    return out.isEmpty ? fallback : out;
  }

  static String sanitizeKeyName(String raw) {
    final StringBuffer buf = StringBuffer();
    for (final int code in raw.trim().codeUnits) {
      final bool isDigit = code >= 0x30 && code <= 0x39;
      final bool isUpper = code >= 0x41 && code <= 0x5A;
      final bool isLower = code >= 0x61 && code <= 0x7A;
      if (isDigit || isUpper || isLower) buf.writeCharCode(code);
    }
    return buf.toString();
  }

  @override
  bool operator ==(Object other) {
    return other is ImeConfig &&
        other.candidatesPerPage == candidatesPerPage &&
        listEquals(other.pagePrevKeys, pagePrevKeys) &&
        listEquals(other.pageNextKeys, pageNextKeys);
  }

  @override
  int get hashCode => Object.hash(
        candidatesPerPage,
        Object.hashAll(pagePrevKeys),
        Object.hashAll(pageNextKeys),
      );

  @override
  String toString() =>
      'ImeConfig(count: $candidatesPerPage, prev: $pagePrevKeys, next: $pageNextKeys)';
}

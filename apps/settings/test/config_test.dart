import 'package:dapeng_settings/src/config.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  group('ImeConfig 默认值', () {
    test('默认 9 个候选、- / = 翻页', () {
      const ImeConfig config = ImeConfig();
      expect(config.candidatesPerPage, 9);
      expect(config.pagePrevKeys, <String>['Minus']);
      expect(config.pageNextKeys, <String>['Equal']);
    });
  });

  group('ImeConfig.fromJson', () {
    test('正常字段全部读到', () {
      final ImeConfig config = ImeConfig.fromJson(<String, Object?>{
        'version': 1,
        'candidates_per_page': 7,
        'page_prev_keys': <String>['LeftBracket', 'PageUp'],
        'page_next_keys': <String>['RightBracket'],
      });
      expect(config.candidatesPerPage, 7);
      expect(config.pagePrevKeys, <String>['LeftBracket', 'PageUp']);
      expect(config.pageNextKeys, <String>['RightBracket']);
    });

    test('越界夹到 3..9', () {
      expect(
        ImeConfig.fromJson(<String, Object?>{'candidates_per_page': 42})
            .candidatesPerPage,
        9,
      );
      expect(
        ImeConfig.fromJson(<String, Object?>{'candidates_per_page': 0})
            .candidatesPerPage,
        3,
      );
    });

    test('缺字段回落默认', () {
      final ImeConfig config =
          ImeConfig.fromJson(<String, Object?>{'candidates_per_page': 5});
      expect(config.candidatesPerPage, 5);
      expect(config.pagePrevKeys, ImeConfig.defaultPagePrevKeys);
      expect(config.pageNextKeys, ImeConfig.defaultPageNextKeys);
    });

    test('类型不对不崩，回落默认', () {
      final ImeConfig config = ImeConfig.fromJson(<String, Object?>{
        'candidates_per_page': <String>['x'],
        'page_prev_keys': 42,
        'page_next_keys': <Object?>[null],
      });
      expect(config.candidatesPerPage, 9);
      expect(config.pagePrevKeys, ImeConfig.defaultPagePrevKeys);
      expect(config.pageNextKeys, ImeConfig.defaultPageNextKeys);
    });

    test('逗号分隔的字符串也接受（与 C++ 的宽松策略一致）', () {
      final ImeConfig config = ImeConfig.fromJson(<String, Object?>{
        'page_prev_keys': 'Comma, PageUp',
      });
      expect(config.pagePrevKeys, <String>['Comma', 'PageUp']);
    });

    test('键名过滤：只留字母数字', () {
      expect(ImeConfig.sanitizeKeyName(' Minus! '), 'Minus');
      expect(ImeConfig.sanitizeKeyName('左←'), '');
    });
  });

  group('ImeConfig 序列化', () {
    test('toJson / fromJson 往返一致', () {
      const ImeConfig original = ImeConfig(
        candidatesPerPage: 6,
        pagePrevKeys: <String>['LeftArrow'],
        pageNextKeys: <String>['RightArrow'],
      );
      final ImeConfig parsed = ImeConfig.fromJson(original.toJson());
      expect(parsed, original);
    });

    test('相等性按内容比较，不按引用', () {
      const ImeConfig a = ImeConfig(candidatesPerPage: 5);
      const ImeConfig b = ImeConfig(candidatesPerPage: 5);
      expect(a, b);
      expect(a.hashCode, b.hashCode);
      expect(a == const ImeConfig(candidatesPerPage: 6), isFalse);
    });
  });
}

// 冒烟测试：验证模块壳的 path 依赖确实接到了共享的 dapeng_settings 包。
// 设置页本身的测试在 apps/settings/test 里，不在壳里重复。
import 'package:dapeng_settings/embedded.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  test('模块能解析共享设置包', () {
    expect(embeddedMain, isA<void Function()>());
  });
}
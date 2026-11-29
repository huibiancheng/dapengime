import 'dart:convert';
import 'dart:io';

import 'package:dapeng_settings/src/config.dart';
import 'package:dapeng_settings/src/config_store.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  late Directory dir;
  late ConfigStore store;

  setUp(() async {
    dir = await Directory.systemTemp.createTemp('dapeng_store_test');
    store = ConfigStore(ConfigLocation(
      directory: dir.path,
      file: File('${dir.path}/config.json'),
      note: '测试',
    ));
  });

  tearDown(() async {
    if (await dir.exists()) await dir.delete(recursive: true);
  });

  test('文件不存在时返回默认值', () async {
    final ImeConfig config = await store.load();
    expect(config, const ImeConfig());
  });

  test('保存后能原样读回，且键名与 C++ 侧一致', () async {
    const ImeConfig source = ImeConfig(
      candidatesPerPage: 7,
      pagePrevKeys: <String>['LeftBracket'],
      pageNextKeys: <String>['RightBracket'],
    );
    await store.save(source);

    final Map<String, Object?> raw =
        jsonDecode(await store.location.file.readAsString())
            as Map<String, Object?>;
    expect(raw['candidates_per_page'], 7);
    expect(raw['page_prev_keys'], <Object?>['LeftBracket']);
    expect(raw['page_next_keys'], <Object?>['RightBracket']);

    expect(await store.load(), source);
  });

  test('保存会自动创建目录', () async {
    final Directory nested = Directory('${dir.path}/a/b');
    final ConfigStore deep = ConfigStore(ConfigLocation(
      directory: nested.path,
      file: File('${nested.path}/config.json'),
      note: '测试',
    ));
    await deep.save(const ImeConfig(candidatesPerPage: 5));
    expect(await deep.location.file.exists(), isTrue);
    expect((await deep.load()).candidatesPerPage, 5);
  });

  test('文件损坏时回落默认值而不是抛异常', () async {
    await store.location.file.writeAsString('{"candidates_per_page": ');
    expect(await store.load(), const ImeConfig());
  });

  test('空文件回落默认值', () async {
    await store.location.file.writeAsString('   ');
    expect(await store.load(), const ImeConfig());
  });

  test('顶层不是对象时回落默认值', () async {
    await store.location.file.writeAsString('[1, 2, 3]');
    expect(await store.load(), const ImeConfig());
  });
}

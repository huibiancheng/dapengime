# 大鹏输入法 · 设置（Flutter）

一份代码，五个平台（Windows / Linux / macOS / Android / iOS）的图形设置页。
它只做一件事：把用户偏好写进输入法读取的 `config.json`（安卓嵌入页不读
config.json，见下面「安卓嵌入」），不碰词典、不联网、不驻留。

![亮色](doc/preview_light.png)

## 能配什么

| 设置项 | JSON 字段 | 取值 | 默认 |
|---|---|---|---|
| 每页候选数 | `candidates_per_page` | 3–9（数字键 1-9 直选） | 9 |
| 上一页键 | `page_prev_keys` | 键名数组 | `["Minus"]` |
| 下一页键 | `page_next_keys` | 键名数组 | `["Equal"]` |

翻页键存"中性键名"（`Minus` / `Equal` / `LeftBracket` …）而不是虚拟键码，
同一份 `config.json` 在 Windows / Linux / macOS 上通用，各平台接入层自己做
"名字 → 本平台键码"的映射（Windows 侧见 `platforms/windows/tsf_ime.cpp` 里的 `VkOfKeyName`）。

`PageUp` / `PageDown` 始终可用，不吃配置。

## 配置文件位置

必须与 `core/src/ime_config.cpp` 完全一致，否则输入法读不到：

| 平台 | 路径 |
|---|---|
| Windows | `%LOCALAPPDATA%\DapengIme\config.json` |
| macOS | `$HOME/Library/Application Support/dapengime/config.json` |
| Linux | `$XDG_DATA_HOME/dapengime/config.json`（回退 `~/.local/share/dapengime`） |
| Android / iOS | 构建时用 `--dart-define=DAPENG_DATA_DIR=<沙盒目录>` 指定 |

文件不存在 = 全部默认值；字段缺失、类型不对、JSON 坏掉都只回落默认，不会让输入法起不来。

```json
{
  "version": 1,
  "candidates_per_page": 9,
  "page_prev_keys": ["Minus"],
  "page_next_keys": ["Equal"]
}
```

## 构建

Windows 需要 Visual Studio 的「使用 C++ 的桌面开发」工作负载：

```bat
build_windows.bat
```

产物会复制到 `platforms\windows\release\settings\`，和 `ime_setup.exe` 放在一起。

其他平台（在各自系统上执行）：

```bash
flutter build linux      # 需要 clang / cmake / GTK3 dev
flutter build macos      # 需要 Xcode
flutter build apk        # 独立预览 APK；安卓真正出包走下面「安卓嵌入」
flutter build ios        # 需要 Xcode + 签名
```

> 本项目刻意不引入任何带原生代码的插件（`path_provider` 之类），
> 这样 Windows 上不需要打开"开发者模式"（软链接权限）就能构建。
> 移动端的沙盒路径改用 `DAPENG_DATA_DIR` 从构建参数传入。

## 安卓嵌入（进 IME，add-to-app）

安卓的设置页不用本工程的独立 APK（独立应用进不了输入法的沙盒），
而是以 add-to-app 嵌进 IME 宿主（`platforms/android`）：

```
apps/settings（本工程：Dart UI 唯一来源）
    ↑ path 依赖
apps/settings_embed（Flutter module 薄壳，main 转调 embeddedMain()）
    ↑ flutter build aar 产出 build/host/outputs/repo
platforms/android（宿主：SettingsActivity = FlutterFragmentActivity + 通道桥）
```

- UI 代码只写在本工程：`lib/embedded.dart`（安卓入口）、
  `lib/src/android_channel.dart`（通道协议）、
  `lib/src/pages/android_settings_page.dart`（安卓设置页）。
- 安卓页没有 config.json 那些项（安卓 IME 不读它），只有：键盘布局、
  英文词库 / 语音包下载与删除、清空用户词库；原生能力全部由宿主
  Java 侧经 MethodChannel/EventChannel 桥接，下载进度走事件流。
- 模块壳刻意不带任何原生插件，宿主侧保持零插件。

### 出包步骤（在有 Android SDK 的机器上）

```bat
cd apps\settings_embed
flutter pub get          :: 生成 .android/（已 gitignore；Flutter 升级后重跑）
flutter build aar        :: 产出 build\host\outputs\repo（debug/profile/release 三个变体）

cd ..\..\platforms\android
:: 用 Android Studio 打开照常构建，或命令行 gradle assembleRelease
```

注意：

- AAR 坐标 `com.dapeng.settings_embed:flutter_<mode>:1`，`1` 是
  `apps/settings_embed/pubspec.yaml` 里 `version: 1.0.0+1` 的构建号；
  改模块版本号要同步改 `platforms/android/app/build.gradle` 的依赖行。
- 宿主 `settings.gradle` 已配好本地仓库和 `download.flutter.io`
  （引擎构件）；构建若报 `download.flutter.io` 连接错误，调整那几行
  仓库顺序，或设环境变量 `FLUTTER_STORAGE_BASE_URL`。
- 改了 Dart 代码：重跑 `flutter build aar`，再重新构建 APK。
- 首次 `flutter build aar` 可能要装 SDK Platform 36（Android Studio
  会提示）；模块自带的 gradle 脚手架用 Gradle 9.5 / AGP 9.3.1，
  与宿主工具链（AGP 8.5.2）互不影响——这正是选 AAR 集成的原因。

## 测试

```bash
flutter analyze
flutter test          # 配置单测 + 桌面设置页 + 安卓嵌入设置页（假桥注入），共 28 个
```

设置页的组件测试用 `MemoryConfigRepository` 注入，不碰真实用户目录；
落盘逻辑由 `ConfigStore` 的 `test/config_store_test.dart` 单独覆盖。

重新生成文档用的预览图（依赖本机 `C:\Windows\Fonts\Deng.ttf`）：

```bash
flutter test tool/preview_test.dart --update-goldens
```

## 目录

```
lib/main.dart                    入口（桌面）
lib/embedded.dart                安卓嵌入入口（settings_embed 模块转调）
lib/src/app.dart                 应用外壳 + 亮/暗主题
lib/src/android_channel.dart     安卓宿主 MethodChannel/EventChannel 协议
lib/src/config.dart              配置模型（与 C++ 逐字段对应）
lib/src/config_store.dart        路径推导 + JSON 读写 + 测试用内存实现
lib/src/key_names.dart           键名标签、翻页键预设
lib/src/pages/settings_page.dart            桌面设置页
lib/src/pages/android_settings_page.dart    安卓嵌入设置页
lib/src/widgets/                 卡片、候选条预览
test/                            单元测试 + 组件测试（含安卓页假桥测试）
tool/preview_test.dart           生成 doc/*.png
doc/                             预览图
```

# settings_embed

大鹏输入法设置页嵌入安卓的薄壳（Flutter module，add-to-app 用）。

**这里不写任何 UI**——设置页代码全在 [`apps/settings`](../settings)，
与桌面端共用同一份 Dart；本壳只做三件事：

1. `pubspec.yaml` 的 `module:` 段声明自己是可嵌入原生宿主的模块；
2. 经 path 依赖引用 `dapeng_settings`（刻意不带任何原生插件，
   宿主侧保持零插件，原生能力全走内置 MethodChannel/EventChannel）；
3. `lib/main.dart` 转调 `dapeng_settings` 的 `embeddedMain()`。

## 本地开发

```bat
flutter pub get      :: 生成 .android/ .ios/ 临时目录（已 gitignore，每次 pub get 重新生成）
flutter analyze
flutter test         :: 冒烟：验证 path 依赖接线正确
```

安卓宿主（`platforms/android`）侧的 gradle 接线与出包步骤见仓库主 README。
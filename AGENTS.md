# AGENTS.md — dapengime（大鹏输入法）协作约定

> 本文件是 AI 代理 / 协作者与项目维护者的工作约定。**动手改代码前先读这里。**
> 维护者：huibiancheng。仓库：`huibiancheng/dapengime`（main 分支）。

## 项目速览

- **大鹏输入法**：纯离线中文拼音输入法。C++ core（平台无关）+ 多平台壳。
- 平台：Linux（ibus）/ Windows / macOS / Android / iOS；安卓设置页是 add-to-app 的 Flutter 模块（`apps/settings` 被 `apps/settings_embed` 复用）。
- 许可：**GPL-3.0（开源默认）+ 商业授权双重**（见 `LICENSE` / `LICENSES/`）。
- Git 历史：当前为**单提交起步**的历史（起点 `a5b6a16`），新提交依次往上叠。

## 工作流程铁律（必须遵守）

### 1. 每完成一个任务 / 代码改动：测试 → commit → push（一次）

- **先测试**：`bash test/run_tests.sh` 必须全过。涉及排序 / 候选质量的改动，再跑
  `python3 tools/eval_ime.py` 对照 `docs/EVAL_BASELINE.md` 确认 top-1 不回退。
- **commit**：信息格式 `type(scope): 中文摘要`（feat / fix / perf / refactor / chore / docs / test …），
  正文列关键改动 + 实测数据。一个逻辑改动 = 一个 commit，不混入无关变更。
- **push（只一次，直连，不走代理）**：
  - 当前环境的 `http_proxy` / `https_proxy` 指向**已损坏的代理**，必须剥掉再推：
    ```sh
    env -u http_proxy -u https_proxy -u HTTP_PROXY -u HTTPS_PROXY \
      git push "https://x-access-token:<TOKEN>@github.com/huibiancheng/dapengime.git" main
    ```
  - `<TOKEN>` 从 `~/github_token.txt` 读取，拼成一次性 URL。**绝不**把 token 写进 git config / remote。
  - 输出用 `sed "s/$TOKEN/***/g"` 掩码，别泄露 token。
  - **只推一次**：成功即完成；**失败就放弃并告诉用户，不要反复重试**。
  - **用户明确要求推送时（"push 一下"/"再推一次"等）：直接执行推送。失败也不要找原因**
    ——不测网络、不试代理/IP、不排查路由、不查 DNS，**直接把推送结果告诉用户**（成功/失败即可）。
    排查网络是用户没要求时的多余动作，用户只要结果。
  - 推成功后同步本地跟踪引用：`git update-ref refs/remotes/origin/main $(git rev-parse HEAD)`。
    推送失败时**不要** update-ref（跟踪引用保持原样）。

### 2. 不要自动打包（除非用户明确命令）

- 代码改完后**绝不**自行产出 deb / APK / rpm / Release 等制品，默认停在 **commit + push**。
- 只有用户明确说"打包 / 构建 / 发版 / 出安装包"时才打包。

### 3. 不把构建产物入库

- `.o`、临时文件、词库二进制等不进仓库（见 `.gitignore`）。词库数据以 GitHub Release 附件分发。

## 版本与发布规则

### 版本号：`VERSION` 文件是唯一源头

- 仓库根 `VERSION`（当前 `0.2.1`）是唯一权威版本号。
- **deb / rpm**：`build-deb.sh` / `build-rpm.sh` 构建时**自动读 VERSION 注入**，无需手改。
  （rpm spec 里的 `Version: 0.1.11` 是占位符，构建时被 `sed` 覆盖，不用管。）
- **Android**：`platforms/android/app/build.gradle` 里的 `versionName` / `versionCode` 是**硬编码**，
  发新版要**手动**把 `versionName` 同步成 VERSION、`versionCode` +1。
- **Flutter 设置模块** `apps/settings/pubspec.yaml` 的 `1.0.0+1` 是模块自身版本，与输入法版本无关，不用同步。

### 发布版本号递增规则（必须遵守）

- **「打包发布 / 发布 / 发版」未显式给版本号时**：把 `VERSION` 的**最小版本号段（patch，x.y.z 的 z）自动 +1**，
  以递增后的版本号发布。例：当前 `0.2.0` → 发布 `0.2.1`；`1.3.7` → 发布 `1.3.8`。
  不允许沿用当前版本号原地重发。
- **只有用户显式指定了某个版本号**（如「发 0.3.0」「发布 1.0.0」）才严格按该版本号发布，不自动加一。
- 发布流程：先递增 `VERSION` 并同步 `build.gradle` 的 `versionName`（`versionCode` +1）→ commit + push →
  按新版本号打包 → 建 `v<版本号>` tag 与 Release 并上传附件。

### 大文件与 Release

- **大二进制**（词库数据 `data/*`、APK）走 **GitHub Release 附件**，不入库。
- **例外**：`models/reranker-8m`（8.2MB 神经重排模型）按维护者要求**直接入库 / 打进包**。

## 打包规则（仅当用户明确下令时执行）

### deb
```sh
bash packaging/linux/deb/build-deb.sh        # 可选 $1 传版本，默认读 VERSION
```

### rpm
```sh
bash packaging/linux/rpm/build-rpm.sh        # 自动读 VERSION 注入 spec
```

### APK（铁律：一次到位，别让用户要求编第二次）

打 APK 前**必须先重编 settings_embed 的 AAR**，否则设置页会**静默**带旧版本：

1. **重编 AAR**（需在沙箱外跑）：
   ```sh
   cd apps/settings_embed && \
   ANDROID_HOME=/home/peng/Android/Sdk JAVA_HOME=/home/peng/opt/jdk17 \
   LD_PRELOAD=platforms/android/build/gradle_fs_shim.so \
   flutter build aar --no-profile --no-debug
   ```
2. **校验 AAR 里的 libapp.so 是新的**（用本次新功能的关键词验证，别只看时间戳）：
   ```sh
   # 找到刚产出的 flutter-release AAR，解出 arm64 libapp.so 看是否含新功能符号
   unzip -p <AAR路径> jni/arm64-v8a/libapp.so | strings | grep -c <功能关键词>
   ```
3. **打 APK**：
   ```sh
   bash platforms/android/tools/build-apk.sh   # 产出 unsigned.apk，脚本内 zipalign + apksigner 签名
   ```
   （`build-apk.sh` 默认 `JAVA_HOME=/home/peng/opt/jdk17`。）

## 代码约定

- **C++17**，core 平台无关；移动端行为差异用编译宏——`DAPENGIME_MOBILE`
  由 Android CMake 与 iOS `project.yml` 定义（控制整句 DP beam 收半档，见 `core/src/ime_sentence.cpp`）。
- **端侧神经重排：全平台无条件编入**（2026-12-28 起去掉 `DAPENGIME_HAVE_RERANK` 宏，ort 成硬依赖）。
  依赖获取：Linux/评测 `tools/fetch_onnxruntime.sh`（C++ 头通用，安卓 include 可被 build.sh/run_tests.sh 复用）+
  系统 `libonnxruntime1.32`；Android 首选 `tools/build_onnxruntime_android_minimal.sh`（按
  `models/reranker-8m/required_operators_and_types.config` 裁剪编译 arm64 minimal so，4.6 MB，
  模型推理与全量版数值一致；`tools/fetch_onnxruntime.sh` 仅作全量回退）；Windows
  `tools/fetch_onnxruntime_windows.bat`；macOS `tools/fetch_onnxruntime_macos.sh`（或 brew）。
  **iOS 例外**：官方无 iOS 预编译产物，`project.yml` 排除 `ime_rerank.cpp`，等 Mac 上出
  ort xcframework 后删 excludes 即恢复。模型目录 `<词库目录>/reranker`，缺失运行时静默降级；
  `DAPENGIME_RERANK=0` 可显式关闭（测试对比用）。
- **改头文件必须全量重编**：给类加成员会改变对象布局，只重编部分 .o 会 ODR 违规 → SIGFPE 崩溃（踩过坑）。
  `test/run_tests.sh` 每次都全量重编，别学增量编译偷懒。
- **性能调参用环境变量旋钮**：`DAPENG_SENT_TOPW/STATES/PERWORD/MARGIN`、`DAPENG_RERANK_CONF`、
  `DAPENG_PRO_FRESH_MS`、`DAPENG_MIX_JUNK_MARGIN`（混输模型负向过滤分差阈值，默认 0.45）等；
  生产默认值写成常量，env 仅用于实验 / 评测覆盖。
- **专业词库**：`ProDicts`（`core/src/ime_pro.*`）。热路径走 `ensure_fresh_throttled()`——
  `enabled.txt`（用户勾选）每次廉价检查、即时生效；pro 文件目录扫描（贵）按 150ms 窗口节流。

## 基准 / 验证方法论

- 基准必须 **`taskset` 绑核**（如 `taskset -c 2`）+ **交替多轮取中位**，否则机器噪声会淹没真实差异。
- 用 `HOME=… XDG_DATA_HOME=…` 隔离环境，避免读到真实用户配置 / 词库。
- 参考 bench 目录：`/tmp/imebench`（`nopro` / `pro` / `proall` 三份数据目录，`proall` = `build/pro_dicts` 全量）。

## 构建环境

- JDK17：`/home/peng/opt/jdk17`；Flutter：`/home/peng/dev/flutter`；Android SDK：`/home/peng/Android/Sdk`（build-tools 35.0.0）。
- Linux deb / rpm 构建依赖（IBus / GLib / ORT 开发前缀）见各 packaging 脚本头部注释。
- 代理现状：`127.0.0.1:37019` 对 github.com 常 502 / 不可达；**git push 一律直连**（剥代理环境变量）。
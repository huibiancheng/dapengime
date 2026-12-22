#!/bin/sh
# Android 侧纯 Java 逻辑的回归测试（不需要模拟器、不需要 gradle、不联网）。
#   1) BackspacePlanner：上屏后回退键必须只是普通删字（纯 Java，只需 JDK）
#   2) SyllableLayout：声韵双拼键位表 / 韵母页 / ü 映射（纯 Java，只需 JDK）
#   3) VoicePack：语音包的解压 / manifest 校验 / zip-slip 防护（需 android.jar 兜类加载）
#   exit code 0 = 全过，1 = 有用例失败。
#
# javac/java 解析顺序：JAVA_HOME（CI 的 setup-java 会设置）→ PATH 上的 javac。
# android.jar 解析顺序：ANDROID_JAR 环境变量 → 本机 Android SDK 常见路径 →
#   仓库 build/android.jar（CI 会先下载到这里）。都找不到时只跳过 VoicePackTest，
#   BackspacePlannerTest 照常运行——不再因为缺 jar 把两侧测试一起静默跳过。
set -e

# 沙箱/低配机上 glibc malloc arena 会把虚拟内存吃满，导致 JVM 起不来
# （Native memory allocation (malloc) failed）。限成 2 个 arena 即可。
MALLOC_ARENA_MAX=2
export MALLOC_ARENA_MAX

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build/test-android"
SRC="$ROOT/platforms/android/app/src/main/java/com/dapeng/ime"

# 解析 javac/java
if [ -n "${JAVA_HOME:-}" ] && [ -x "$JAVA_HOME/bin/javac" ]; then
    JAVAC="$JAVA_HOME/bin/javac"
    JAVA="$JAVA_HOME/bin/java"
elif command -v javac >/dev/null 2>&1; then
    JAVAC=javac
    JAVA=java
else
    echo "找不到 javac（未设 JAVA_HOME，PATH 上也没有），跳过 Android 侧测试" >&2
    exit 0
fi

rm -rf "$OUT"
mkdir -p "$OUT"

# 1) BackspacePlannerTest：BackspacePlanner 不引用任何 Android 类型，
#    有 JDK 就能编译运行。
"$JAVAC" -encoding UTF-8 -d "$OUT" \
    "$SRC/BackspacePlanner.java" \
    "$ROOT/test/android/BackspacePlannerTest.java"
"$JAVA" -cp "$OUT" BackspacePlannerTest

# 2) SyllableLayoutTest：声韵双拼表是纯数据类，不引用 Android 类型，JDK 就能跑。
"$JAVAC" -encoding UTF-8 -d "$OUT" \
    "$SRC/SyllableLayout.java" \
    "$ROOT/test/android/SyllableLayoutTest.java"
"$JAVA" -cp "$OUT" SyllableLayoutTest

# 3) VoicePackTest：VoicePack 引用了 android.content.Context / android.os.Handler，
#    编译期需要 android.jar；被测试的 unpack() 不碰这些类，运行时只要有
#    android.jar 兜住类加载就行。
ANDROID_JAR=${ANDROID_JAR:-}
if [ -z "$ANDROID_JAR" ] || [ ! -f "$ANDROID_JAR" ]; then
    for f in /home/peng/android-sdk/platforms/android-*/android.jar "$ROOT/build/android.jar"; do
        [ -f "$f" ] && ANDROID_JAR=$f && break
    done
fi
if [ -z "$ANDROID_JAR" ]; then
    echo "找不到 android.jar（设置 ANDROID_JAR 或装 Android SDK），跳过 VoicePackTest；BackspacePlannerTest 已运行" >&2
    exit 0
fi
"$JAVAC" -encoding UTF-8 -d "$OUT" \
    "$SRC/VoicePack.java" \
    "$ROOT/test/android/VoicePackTest.java" \
    -cp "$OUT:$ANDROID_JAR"
"$JAVA" -cp "$OUT:$ANDROID_JAR" com.dapeng.ime.VoicePackTest
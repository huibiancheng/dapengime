#!/bin/sh
# Android 侧纯 Java 逻辑的回归测试（不需要模拟器、不需要 gradle、不联网）。
#   1) BackspacePlanner：上屏后回退键必须只是普通删字
#   2) VoicePack：语音包的解压 / manifest 校验 / zip-slip 防护
#   exit code 0 = 全过，1 = 有用例失败。
set -e

# 沙箱/低配机上 glibc malloc arena 会把虚拟内存吃满，导致 JVM 起不来
# （Native memory allocation (malloc) failed）。限成 2 个 arena 即可。
MALLOC_ARENA_MAX=2
export MALLOC_ARENA_MAX

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build/test-android"
JAVA_HOME=${JAVA_HOME:-/home/peng/opt/jdk17}
JAVAC="$JAVA_HOME/bin/javac"
JAVA="$JAVA_HOME/bin/java"

if [ ! -x "$JAVAC" ]; then
    echo "找不到 javac（JAVA_HOME=$JAVA_HOME），跳过 Android 侧测试" >&2
    exit 0
fi

rm -rf "$OUT"
mkdir -p "$OUT"

# VoicePack 引用了 android.content.Context / android.os.Handler，编译期需要 android.jar；
# 被测试的 unpack() 不碰这些类，所以运行时只要有 android.jar 兜住类加载就行。
ANDROID_JAR=${ANDROID_JAR:-}
if [ -z "$ANDROID_JAR" ] || [ ! -f "$ANDROID_JAR" ]; then
    for f in /home/peng/android-sdk/platforms/android-*/android.jar; do
        [ -f "$f" ] && ANDROID_JAR=$f && break
    done
fi
if [ -z "$ANDROID_JAR" ]; then
    echo "找不到 android.jar（设置 ANDROID_JAR 或装 Android SDK），跳过 Android 侧测试" >&2
    exit 0
fi

"$JAVAC" -encoding UTF-8 -d "$OUT" \
    "$ROOT/platforms/android/app/src/main/java/com/dapeng/ime/BackspacePlanner.java" \
    "$ROOT/platforms/android/app/src/main/java/com/dapeng/ime/VoicePack.java" \
    "$ROOT/test/android/BackspacePlannerTest.java" \
    "$ROOT/test/android/VoicePackTest.java" \
    -cp "$ANDROID_JAR"

"$JAVA" -cp "$OUT:$ANDROID_JAR" BackspacePlannerTest
"$JAVA" -cp "$OUT:$ANDROID_JAR" com.dapeng.ime.VoicePackTest

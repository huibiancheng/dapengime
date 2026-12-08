#!/bin/sh
# Android 侧纯 Java 逻辑的回归测试（不需要模拟器、不需要 gradle）。
#   目前覆盖 BackspacePlanner：回退键在上屏后必须只是普通删字。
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

# 只编译不依赖 Android SDK 的纯 Java 类，加上对应的测试
"$JAVAC" -encoding UTF-8 -d "$OUT" \
    "$ROOT/platforms/android/app/src/main/java/com/dapeng/ime/BackspacePlanner.java" \
    "$ROOT/test/android/BackspacePlannerTest.java"

exec "$JAVA" -cp "$OUT" BackspacePlannerTest

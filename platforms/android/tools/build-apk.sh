#!/bin/sh
# 构建 Android release APK（本机/受限容器都适用）。
#
# 三件事都封在这里，省得每回重新踩：
#   1. MALLOC_ARENA_MAX=2：glibc arena 会吃光 4GB 虚拟内存，JVM 随机崩在 malloc
#   2. gradle_fs_shim：容器 seccomp 拦了 futimesat/futimens/fchmod，AGP 的资源合并
#      会报「不允许的操作」。编译成 so 后 LD_PRELOAD 上去就好（普通机器上无害）
#   3. 堆参数：collectReleaseDependencies 需要 2560m，但类空间要压到 256m 才装得下
#
# 用法：platforms/android/tools/build-apk.sh [额外的 gradle 参数]
# 产物：app/build/outputs/apk/release/app-release-unsigned.apk（还要 apksigner 签名）
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ANDROID_DIR=$(CDPATH= cd -- "$HERE/.." && pwd)
# AGP 8.11.1 要求 Gradle >= 8.13；8.7 与 AGP 8.11 不兼容。
GRADLE=${GRADLE:-/home/peng/opt/gradle-8.13/bin/gradle}
JAVA_HOME=${JAVA_HOME:-/home/peng/opt/jdk17}
export JAVA_HOME
export MALLOC_ARENA_MAX=2

SHIM="$ANDROID_DIR/build/gradle_fs_shim.so"
if command -v gcc >/dev/null 2>&1; then
    mkdir -p "$ANDROID_DIR/build"
    if gcc -shared -fPIC -O2 -o "$SHIM" "$HERE/gradle_fs_shim.c" -ldl 2>/dev/null; then
        LD_PRELOAD="$SHIM"
        export LD_PRELOAD
    fi
fi

cd "$ANDROID_DIR"
exec "$GRADLE" assembleRelease --no-daemon \
    -Dorg.gradle.workers.max=2 \
    -Dorg.gradle.jvmargs="-Xmx2560m -XX:CompressedClassSpaceSize=256m -XX:MaxMetaspaceSize=512m -Dfile.encoding=UTF-8" \
    -x lintVitalRelease -x lint "$@"

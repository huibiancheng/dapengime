#!/bin/sh
# Dapeng IME 全套测试 runner（Linux / macOS，与 run_tests.bat 同构）
#   编译全部 core 源码与 test/ 下每个测试，然后依次跑：
#     [3] data/ 与 manifest.json 清单核对（需要 python >= 3.8）
#     [4] test_regress    423 条回归断言（需要 data/）
#     [5] test_config     配置模块自检
#     [6] test_user_trie  用户词库快照 / WAL（写 build/test_user_trie.dat）
#     [7] test_learn      学词链路（带断言，临时用户词文件）
#     [8] test_english    英文词库 + 中英混输（fixture、真实数据、会话流程）
#     [9] test_core       引擎冒烟（空输入；崩溃即失败）
#     [10] check_builders Python/C++ 双构建器输出逐字节一致（需要 python + g++）
#     [11] Android 侧 Java 用例（run_android_tests.sh，无 JDK 时自行跳过）
#   退出码 0 = 全过，1 = 有失败。每一步都会跑完，一次调用报出所有问题。
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build"
FAIL=0
CXX=${CXX:-g++}

mkdir -p "$OUT/obj"

# --- [1/10] core objects ------------------------------------------------------
echo "[1/10] Compiling core sources ..."
CORE="ime_fst ime_core ime_session ime_t9 ime_emoji ime_english ime_pro ime_user_trie ime_config ime_tables ime_fuzzy ime_sentence ime_query ime_query_t9"
OBJS=""
for s in $CORE; do
    "$CXX" -std=c++17 -O2 -I"$ROOT/core/include" -c "$ROOT/core/src/$s.cpp" -o "$OUT/obj/$s.o" || exit 1
    OBJS="$OBJS $OUT/obj/$s.o"
done

# --- [2/10] test executables --------------------------------------------------
echo "[2/10] Linking test executables ..."
for t in test_regress test_config test_user_trie test_learn test_english test_pro test_core; do
    "$CXX" -std=c++17 -O2 -I"$ROOT/core/include" -I"$ROOT/core/src" -I"$ROOT/test" \
        "$ROOT/test/$t.cpp" $OBJS -o "$OUT/$t" -lpthread || exit 1
done

# 探测可用的 python（>=3.8）；找不到就跳过清单/构建器检查
PY=""
for p in python3 python; do
    if command -v "$p" >/dev/null 2>&1 \
       && "$p" -c 'import sys; raise SystemExit(0 if sys.version_info >= (3, 8) else 1)' >/dev/null 2>&1; then
        PY=$p
        break
    fi
done

# test_user_trie 用相对 build/ 路径 → 所有测试都在仓库根目录下运行
cd "$ROOT"

echo "[3/10] Manifest check (data/ vs data/manifest.json) ..."
if [ -n "$PY" ]; then
    if "$PY" "$ROOT/tools/verify_manifest.py" "$ROOT/data"; then :; else FAIL=1; fi
else
    echo "      [SKIP] no working python found (needed for manifest / builder checks)"
fi

echo "[4/10] test_regress (423 regression assertions) ..."
if "$OUT/test_regress" "$ROOT/data" "$@"; then :; else FAIL=1; fi

echo "[5/10] test_config ..."
if "$OUT/test_config"; then :; else FAIL=1; fi

echo "[6/10] test_user_trie ..."
if "$OUT/test_user_trie"; then :; else FAIL=1; fi

echo "[7/10] test_learn ..."
rm -f "$OUT/test_learn_user.txt"
if "$OUT/test_learn" "$ROOT/data/base.fst" "$ROOT/data/keys.bin" "$ROOT/data/candidates.bin" "$OUT/test_learn_user.txt"; then :; else FAIL=1; fi
rm -f "$OUT/test_learn_user.txt"

echo "[8/10] test_english ..."
if "$OUT/test_english"; then :; else FAIL=1; fi

echo "[8b/10] test_pro (专业词库 + 用户词清空) ..."
if "$OUT/test_pro"; then :; else FAIL=1; fi

echo "[9/10] test_core (smoke) ..."
rm -f "$OUT/test_core_user.txt"
if printf '\n' | "$OUT/test_core" "$ROOT/data/base.fst" "$ROOT/data/keys.bin" "$ROOT/data/candidates.bin" "$OUT/test_core_user.txt" >/dev/null; then :; else FAIL=1; fi
rm -f "$OUT/test_core_user.txt"

echo "[10/10] check_builders (Python vs C++ builder identity) ..."
if [ -n "$PY" ]; then
    if "$PY" "$ROOT/tools/check_builders.py"; then :; else FAIL=1; fi
else
    echo "      [SKIP] no working python found"
fi

# --- [11] Android 侧 Java 用例（脚本自带无 JDK 跳过逻辑）----------------------
if [ -f "$ROOT/test/run_android_tests.sh" ]; then
    if sh "$ROOT/test/run_android_tests.sh"; then :; else FAIL=1; fi
fi

echo
if [ "$FAIL" -ne 0 ]; then
    echo "[RESULT] FAILURES detected - see output above" >&2
    exit 1
fi
echo "[RESULT] all steps passed"
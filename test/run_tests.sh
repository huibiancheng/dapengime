#!/bin/sh
# Dapeng IME regression suite (POSIX)
#   build test_regress from test/ and run every assertion.
#   exit code 0 = all pass, 1 = something broke.
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build"
mkdir -p "$OUT"

${CXX:-g++} -std=c++17 -O2 -I"$ROOT/core/include" \
    "$ROOT/test/test_regress.cpp" \
    "$ROOT/core/src/ime_fst.cpp" \
    "$ROOT/core/src/ime_core.cpp" \
    "$ROOT/core/src/ime_t9.cpp" \
    "$ROOT/core/src/ime_session.cpp" \
    "$ROOT/core/src/ime_emoji.cpp" \
    "$ROOT/core/src/ime_user_trie.cpp" \
    "$ROOT/core/src/ime_config.cpp" \
    "$ROOT/core/src/ime_tables.cpp" \
    "$ROOT/core/src/ime_fuzzy.cpp" \
    "$ROOT/core/src/ime_sentence.cpp" \
    "$ROOT/core/src/ime_query.cpp" \
    "$ROOT/core/src/ime_query_t9.cpp" \
    -o "$OUT/test_regress" -lpthread

# Android 侧纯 Java 逻辑（回退键决策等）也一起过一遍，防止平台侧行为回归
if [ -f "$ROOT/test/run_android_tests.sh" ]; then
    sh "$ROOT/test/run_android_tests.sh" || { echo "[FAIL] Android 侧测试未通过" >&2; exit 1; }
fi

exec "$OUT/test_regress" "$ROOT/data" "$@"
